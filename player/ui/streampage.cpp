#include "streampage.h"

#include "../core/gesture.h"
#include "accent.h"
#include "size.h"

namespace fd {

namespace {

int px64(pos64 u) { return (int)((((u * tok::u) >> kFxBits) + kHalf) >> kFxBits); }

}

void ServiceRows::fill(int row, Row& out) const
{
    (void)row;
    out.kind = Row::Item;
    out.primary = "TIDAL";
    out.secondary = "not installed";
    out.count_line = true;
}

bool ServiceRows::find(uint64_t k, int& row, int& col) const
{
    if (k < 1 || k > (uint64_t)count())
        return false;
    row = (int)k - 1;
    col = 0;
    return true;
}

void StreamPage::start()
{
    chrome_.measure(fonts_, "stream", {});
    list_.attach(&rows_, sz().rowHeight, tok::contentTop, content_bottom());
}

void StreamPage::open(int64_t now)
{
    list_.reset_model(&rows_, now, 0);
    list_.set_focus(0, 0, now, false);
    list_.scroll().set(0);
    dirty_ = true;
}

void StreamPage::set_library(std::shared_ptr<const Snapshot> s, int64_t now)
{
    (void)now;
    snap_ = std::move(s);
}

Rect StreamPage::content_rect() const { return {0, px(tok::contentTop), kPortraitW, px(content_bottom())}; }

void StreamPage::draw_content(Canvas& c, int64_t now, bool hide_focus)
{
    c.vgradient(content_rect(), tok::color_bg, accent(), alpha256(tok::pageSurface_alphaTop), 0, 0, kPortraitH);
    if (!hide_focus)
        draw_focus_bar(c, px64((pos64)list_.top() + list_.bar_top(now) - list_.offset()), list_.pitch());
    for (int r = list_.first_visible(); r <= list_.last_visible(); r++) {
        int top = px64((pos64)list_.top() + (pos64)r * list_.pitch() - list_.offset());
        fx a = list_.row_alpha(r, now, tok::type_listPrimary_alpha, tok::type_listPrimary_alphaDim);
        if (!draw_list_row(c, fonts_, &glyphs_, list_.slot(r), top, a, false))
            retry_ = true;
    }
}

void StreamPage::render(Canvas& c, int64_t now, fx fly, bool hide_focus)
{
    retry_ = false;
    Rect band = fly ? Rect{0, 0, kPortraitW, px(tok::pivotBottom)} : kScreen;
    c.set_clip(band);
    c.vgradient(band, tok::color_bg, accent(), alpha256(tok::pageSurface_alphaTop), 0, 0, kPortraitH);
    if (!chrome_.draw(c, fonts_, fly, now))
        retry_ = true;
    if (!fly) {
        c.set_clip(content_rect());
        draw_content(c, now, hide_focus);
        paint_thumb(c, now);
        drawn_off_ = list_.offset();
    }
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
    case Ev::TouchDown:
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_list_ = e.y >= tok::contentTop;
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
            return Act::None;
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
