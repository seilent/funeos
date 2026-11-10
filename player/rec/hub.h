#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "../core/event.h"
#include "../core/gesture.h"
#include "../core/scroll.h"
#include "../core/tween.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/present.h"
#include "../ui/hud.h"
#include "../ui/overlay.h"
#include "../ui/pagemove.h"
#include "../ui/rows.h"
#include "state.h"

namespace fd::rec {

struct Progress {
    std::string header, step, count;
    uint64_t done = 0, total = 0;
};

class HubPage {
public:
    enum class Form : uint8_t { Hub, Park, Working, Progress, Page };

    explicit HubPage(Fonts& f) : fonts_(f) { motion_.set_panes(scratch_.surface(), page_.surface()); }
    HubPage(const HubPage&) = delete;
    HubPage& operator=(const HubPage&) = delete;
    void park(const std::string& line);
    void working(const std::string& line);
    void hub(const std::string& line, const std::vector<Item>& items, int focus);
    void progress(const Progress& p);
    void open_page(const std::string& word, const std::vector<Item>& rows, int from, int64_t now);
    void page_rows(const std::vector<Item>& rows);
    bool back(int64_t now);
    bool take_sub(std::string& key, std::string& word);
    void toast(const std::string& line, const std::string& sub, int64_t now);
    void dark(int64_t now);
    void light(int64_t now);
    int event(const Event& e, int64_t now);
    int tap_row(int item, int64_t now);
    int answer(bool yes, int64_t now);
    int item(int n, int64_t now);
    bool switch_pivot(Pivot p, int64_t now);
    void home(int64_t now);
    Form form() const { return form_; }
    const Progress& prog() const { return prog_; }
    const std::string& header() const { return title_; }
    const std::vector<Item>& sub_rows() const { return sub_.rows; }
    int sub_focus() const { return sub_.focus; }
    bool head_focus() const { return sub_.head; }
    bool is_dark() const { return dark_; }
    bool toast_bottom() const { return toast_.bottom(); }
    int under_draws() const { return under_draws_; }
    int row_draws() const { return row_draws_; }
    Surface dialog_layer() { return layer_.surface(); }
    Surface dialog_page() { return page_.surface(); }
    int64_t ink_span_px() const
    {
        int64_t n = 0;
        for (size_t y = 0; y < ink_x0_.size(); y++)
            n += ink_x1_[y] - ink_x0_[y];
        return n;
    }
    Rect dialog_ink() const { return ink_; }
    bool band_only(int64_t now) const
    {
        std::vector<int> rows;
        return band_rows(now, frame_at_, rows);
    }
    bool touching() const { return down_ || head_down_; }
    Pivot pivot() const;
    bool shown(Pivot p) const;
    int focus() const { return focus_; }
    bool moved() const { return moved_; }
    bool confirm_open() const { return over_ && !closing_; }
    bool confirming() const { return (over_ && !closing_) || ask_next_; }
    bool settled(int64_t now) const
    {
        return !moving(now) && !(over_ && closing_) && !motion_.active(now) && !paging(now);
    }
    bool quiet(int64_t now) const { return settled(now) && !over_ && !toast_.visible(now); }
    bool hits(fx x, fx y) const;
    fx row_y(int item) const;
    fx sub_y(int row) const;
    const std::vector<Item>& items() const { return items_; }
    void frame(int64_t now, Presenter& p);
    bool animating(int64_t now, bool dots = true) const;
    int64_t wake_at(int64_t now) const;
    const char* motion(int64_t now) const;

private:
    enum class Ask : uint8_t { Row, Choose, Sure };
    struct Sub {
        std::string word;
        std::vector<Item> rows;
        int focus = 0, prev = -1;
        bool head = false;
        Row row = Row::Mount;
    };
    struct Side {
        std::string text;
        TextStyle st;
        fx x = 0, y = 0, s = kOne, look = kOne;
    };

    void close(int64_t now);
    void open_ask(int item, int at, int64_t now);
    void open_choices(int row, int64_t now);
    int dialog_pick(int it, int64_t now);
    int confirm_yes(int64_t now);
    void settle(int64_t now);
    bool moving(int64_t now) const;
    bool paging(int64_t now) const { return pmove_.live() && now < pmove_.end_at(); }
    int duration() const;
    int activate(int item, int64_t now);
    void move_focus(int to, int64_t now);
    void step_focus(int dir, int64_t now);
    void sub_focus_to(int to, bool head, int64_t now);
    void sub_event(const Event& e, bool tap, int64_t now);
    void measure();
    std::vector<int> shown_items(Pivot p) const;
    std::vector<Pivot> pivots() const;
    int index_in(int item) const;
    fx rows_top(Pivot p) const;
    int row_hit(fx x, fx y) const;
    int sub_hit(fx x, fx y) const;
    bool head_hit(fx x, fx y) const;
    void land();
    void leave(int64_t now);
    uint64_t pane_stamp() const;
    int pivot_drag(const Event& e, int64_t now);
    void cancel_touch();
    void flash(int item, int64_t now);
    void keep_in_view(Scroll& sc, int k, fx view, int64_t now);
    void limits();
    void scroll_to_focus();
    void focus_in_view(int64_t now);
    pos64 off(Pivot p) const { return p == scroll_pivot_ ? scroll_.pos() : 0; }
    bool lit(int64_t now) const { return down_ || now < flash_until_; }
    Side row_side(int item) const;
    Side head_side() const;
    void start_move(MoveKind k, const Side& a, const Side& b, int64_t now);
    void draw_word(Canvas& c, const Side& sd, fx s, fx x, fx y, int a256, int bottom);
    void draw_head(Canvas& c, const std::string& word, const TextStyle& st, int a256);
    void draw_form(Canvas& c);
    void draw_lines(Canvas& c);
    void draw_content(Canvas& c, Pivot p, int64_t now, int hide = -1, int only = -1);
    void draw_sub(Canvas& c, int64_t now, int only = -1);
    bool band_rows(int64_t now, int64_t was, std::vector<int>& rows) const;
    bool ends(int64_t now) const;
    void warm_dialog(int item);
    Rect row_rect(int item) const;
    Rect layer_ink();
    void scan_page(int y0, int y1);
    void scrim_page(const Surface& dst, int a);
    int bar_fill() const;
    Rect count_box() const;
    int64_t band_at(int64_t now) const;
    void draw_band(Canvas& c, int64_t now, bool ground);
    void draw_page(Canvas& c, int64_t now);
    void draw_move(Canvas& c, const Surface& dst, int64_t now);
    void bands(Pivot p, std::vector<fx>& tops, std::vector<fx>& heights) const;

    Fonts& fonts_;
    Form form_ = Form::Hub;
    bool over_ = false, closing_ = false, down_ = false, dirty_ = true, moved_ = false, dark_ = false, black_ = false;
    int64_t over_at_ = 0, dots_at_ = -1, off_at_ = -1, band_next_ = 0, text_at_ = 0;
    bool band_ok_ = false, page_ok_ = false, page_base_ = false, layer_ok_ = false, glow_ok_ = false;
    bool content_dirty_ = false;
    Rect ink_{};
    std::vector<Pix> ground_row_;
    std::vector<int> ink_x0_, ink_x1_;
    int under_draws_ = 0, row_draws_ = 0;
    int64_t flash_until_ = -1, frame_at_ = -1;
    uint64_t gen_ = 0;
    Scroll scroll_{ScrollKind::List}, sub_scroll_{ScrollKind::List};
    Pivot scroll_pivot_ = Pivot::Boot;
    Velocity vel_;
    bool drag_ = false;
    int band_fill_ = -2;
    std::string band_text_;
    fx down_x_ = 0, down_y_ = 0;
    std::string line_, title_ = "recovery";
    std::vector<Item> items_;
    std::vector<std::string> menu_items_;
    std::vector<const char*> names_;
    std::vector<Pivot> shown_;
    Pivot active_ = Pivot::Boot;
    int focus_ = 0, prev_focus_ = -1, ask_item_ = 0, ask_at_ = 0, down_item_ = -1;
    bool ask_next_ = false, head_down_ = false;
    Ask ask_ = Ask::Row;
    int ask_confirm_ = -1;
    bool picked_ = false;
    std::string ask_key_, sure_ask_, sure_word_, pick_key_, pick_word_;
    std::vector<fx> out_tops_, out_heights_, in_tops_, in_heights_;
    Progress prog_;
    Sub sub_;
    PageMove pmove_;
    bool push_ = false;
    Side leave_side_, arrive_side_;
    int row_bottom_ = 0;
    Tween mix_, sub_mix_;
    Chrome chrome_;
    PivotMotion motion_;
    Gesture swipe_;
    PressGlow glow_;
    Menu menu_;
    Toast toast_;
    Buffer page_, layer_, scratch_;
    Rect bounds_;
};

}
