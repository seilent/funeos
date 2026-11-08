#include "streampage.h"

#include "../core/gesture.h"
#include "accent.h"
#include "size.h"

namespace fd {

namespace {

int px64(pos64 u) { return (int)((((u * ppu()) >> kFxBits) + kHalf) >> kFxBits); }

uint64_t hash_id(const std::string& s)
{
    uint64_t h = 1469598103934665603ull;
    for (unsigned char ch : s)
        h = (h ^ ch) * 1099511628211ull;
    return h | 1;
}

}

std::string stream_home_sub(const std::vector<StreamRow>& rows, int max64,
                            const std::function<int(const std::string&)>& width64)
{
    std::string in;
    for (const StreamRow& r : rows) {
        if (r.signed_in != 1)
            continue;
        std::string more = in.empty() ? r.name : in + " " + r.name;
        if (!in.empty() && width64(more) > max64)
            break;
        in = more;
    }
    return in.empty() ? "not signed in" : in;
}

std::vector<std::string> stream_split(const std::string& text, int max64,
                                      const std::function<int(const std::string&)>& width64)
{
    if (width64(text) <= max64)
        return {text};
    for (size_t b = text.rfind(' '); b != std::string::npos && b > 0; b = text.rfind(' ', b - 1))
        if (width64(text.substr(0, b)) <= max64)
            return width64(text.substr(b + 1)) <= max64 ? std::vector<std::string>{text.substr(0, b), text.substr(b + 1)}
                                                        : std::vector<std::string>{};
    return {};
}

std::vector<std::string> stream_split_clip(const std::string& text, int max64,
                                           const std::function<int(const std::string&)>& width64)
{
    std::vector<std::string> v = stream_split(text, max64, width64);
    if (!v.empty() || text.empty())
        return v;
    for (size_t b = text.rfind(' '); b != std::string::npos && b > 0; b = text.rfind(' ', b - 1))
        if (width64(text.substr(0, b)) <= max64)
            return {text.substr(0, b), text.substr(b + 1)};
    return {text};
}

void ServiceRows::fill(int row, Row& out) const
{
    const StreamRow& r = v[(size_t)row];
    out.kind = Row::Item;
    out.primary = r.name;
    out.secondary = r.state;
    out.count_line = true;
}

uint64_t ServiceRows::key(int row, int) const { return hash_id(v[(size_t)row].id); }

bool ServiceRows::find(uint64_t k, int& row, int& col) const
{
    for (int r = 0; r < count(); r++)
        if (key(r, 0) == k) {
            row = r;
            col = 0;
            return true;
        }
    return false;
}

void StreamPage::start()
{
    chrome_.measure(fonts_, "streaming", {});
    list_.attach(&rows_, sz().rowHeight, tok::page_contentTop, content_bottom());
    list_.press_rows = true;
}

void StreamPage::open(int64_t now)
{
    pick_ = -1;
    list_.reset_model(&rows_, now, 0);
    if (rows_.count())
        list_.set_focus(0, 0, now, false);
    list_.scroll().set(0);
    dirty_ = true;
}

void StreamPage::set_rows(const std::vector<StreamRow>& rows, int64_t now)
{
    if (rows == rows_.v)
        return;
    bool same = rows.size() == rows_.v.size();
    for (size_t i = 0; same && i < rows.size(); i++)
        same = rows[i].id == rows_.v[i].id;
    rows_.v = rows;
    if (!list_.model())
        return;
    if (!same) {
        uint64_t key = list_.model()->count() ? list_.focus_key() : 0;
        pick_ = -1;
        list_.reset_model(&rows_, now, key);
    }
    list_.invalidate();
    dirty_ = true;
}

const StreamRow* StreamPage::focused() const
{
    int r = list_.focus_row();
    return r >= 0 && r < rows_.count() ? &rows_.v[(size_t)r] : nullptr;
}

const StreamRow* StreamPage::picked() const
{
    return pick_ >= 0 && pick_ < rows_.count() ? &rows_.v[(size_t)pick_] : nullptr;
}

void StreamPage::set_library(std::shared_ptr<const Snapshot> s, int64_t now)
{
    (void)now;
    snap_ = std::move(s);
}

Rect StreamPage::content_rect() const { return {0, px(tok::page_contentTop), kPortraitW, px(content_bottom())}; }

void StreamPage::draw_content(Canvas& c, int64_t now, bool hide_focus)
{
    page_ground(c, content_rect());
    if (!hide_focus && rows_.count())
        draw_focus_bar(c, px64((pos64)list_.top() + list_.bar_top(now) - list_.offset()), list_.pitch());
    for (int r = list_.first_visible(); r <= list_.last_visible(); r++) {
        int top = px64((pos64)list_.top() + (pos64)r * list_.pitch() - list_.offset());
        fx a = list_.row_alpha(r, now, tok::type_listPrimary_alpha, tok::type_listPrimary_alphaDim);
        if (!draw_list_row(c, fonts_, &glyphs_, list_.slot(r), top, a, false))
            retry_ = true;
    }
}

void StreamPage::render(Canvas& c, int64_t now, bool bare, bool hide_focus)
{
    retry_ = false;
    c.set_clip(kScreen);
    page_ground(c, kScreen);
    if (!bare && !chrome_.draw(c, fonts_, now))
        retry_ = true;
    c.set_clip(content_rect());
    draw_content(c, now, hide_focus);
    paint_thumb(c, now);
    drawn_off_ = list_.offset();
    c.set_clip(kScreen);
    drawn_at_ = now;
    dirty_ = retry_;
}

bool StreamPage::selection(std::vector<uint32_t>& tracks, uint32_t& start) const
{
    tracks.clear();
    start = 0;
    return false;
}

DetailPage::Act StreamPage::event(const Event& e, int64_t now)
{
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        list_.move(e.kind == Ev::KnobCw ? 1 : -1, now);
        return Act::None;
    case Ev::KnobSelect:
        pick_ = list_.focus_row();
        return picked() ? Act::Open : Act::None;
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
            pick_ = row;
            return picked() ? Act::Open : Act::None;
        }
        if (touch_tap(touch_x_, touch_y_, e.x, e.y) && chrome_.header_hit(touch_x_, touch_y_))
            return Act::Back;
        return Act::None;
    }
    default:
        return Act::None;
    }
}

}
