#pragma once
#include <string>
#include <vector>

#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../lib/section.h"
#include "list.h"

namespace fd {

class ItemsModel : public ListModel {
public:
    std::vector<std::string> items;
    int count() const override { return (int)items.size(); }
    void fill(int row, Row& out) const override { out.primary = items[row]; }
    uint64_t key(int row, int) const override { return (uint64_t)row + 1; }
    bool find(uint64_t key, int& row, int& col) const override
    {
        row = (int)key - 1;
        col = 0;
        return row >= 0 && row < count();
    }
};

class Menu {
public:
    enum Form { Sheet, Dialog };
    void open(Form f, const std::string& title, const std::vector<std::string>& items, int64_t now,
              bool read_only = false, int mixed_row = -1, bool mixed_title = false, int lead = 0);
    Form form() const { return form_; }
    bool read_only() const { return read_only_; }
    void value(int focus, int mark, bool wrap, int64_t now);
    bool step(int delta, int64_t now, bool hold = false);
    ListView& list() { return list_; }
    int focus() const { return list_.focus_row(); }
    const std::string& title() const { return title_; }
    Rect render(Canvas& c, Fonts& f, int64_t now);
    int panel_h() const { return panel_h_; }
    int first() const { return first_; }
    bool scroll_to(int first, int64_t now);
    int hit(fx y) const;
    bool title_hit(fx x, fx y) const;
    bool animating(int64_t now) const { return list_.animating(now); }

private:
    Form form_ = Dialog;
    bool read_only_ = false, mixed_title_ = false, value_ = false, wrap_ = false;
    int mixed_row_ = -1, lead_ = 0, mark_ = -1;
    std::string title_;
    ItemsModel model_;
    ListView list_;
    int panel_h_ = 0, first_ = 0, shown_ = 0, pin_ = 0;
    fx items_top_ = 0;
    Rect title_rect_;
};

class JumpGrid {
public:
    void open(const bool avail[kSectionCount], int section);
    int focus() const { return focus_; }
    bool step(int delta);
    Rect render(Canvas& c, Fonts& f);
    int hit(fx x, fx y) const;
    bool has(int i) const { return i >= 0 && i < kSectionCount && avail_[i]; }

private:
    fx cell_x(int slot) const;
    fx cell_y(int slot) const;

    bool avail_[kSectionCount] = {};
    int focus_ = -1;
};

}
