#pragma once
#include <string>
#include <vector>

#include "../core/input.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "eqstore.h"
#include "list.h"
#include "rows.h"

namespace fd {

class EqPage {
public:
    enum class Act { None, Back, Changed };
    struct ERow {
        enum Kind { Profile, Preamp, Band, Sub, Mode, Preset, Auto, Gain } kind = Profile;
        int band = -1;
        EqField field = EqField::Type;
        std::string title, value;
    };

    explicit EqPage(Fonts& f) : fonts_(f) {}
    void start();
    void open(EqStore* store, int pivot, int64_t now);
    void sync(int64_t now);
    void set_scratch(Surface s) { scratch_ = s; }
    void confirm();
    bool cancel(int64_t now);
    Act event(const Event& e, int64_t now);
    bool coarse(int delta, int64_t now);
    void render(Canvas& c, int64_t now, fx fly, bool hide_focus);
    Rect update(Canvas& c, int64_t now);
    bool step(int64_t now) { return pane().step(now); }
    bool animating(int64_t now) const;
    bool idle(int64_t now) const;
    bool pressed_item() const { return touch_list_ && pane().pressed_row() >= 0; }
    void cancel_touch();
    void invalidate() { dirty_ = true; }
    void land();
    bool editing() const { return editing_; }
    int pivot() const { return pivot_; }
    void switch_pivot(int p, int64_t now);
    ListView& pane() { return panes_[pivot_]; }
    const ListView& pane() const { return panes_[pivot_]; }
    const std::vector<ERow>& rows() const { return rows_[pivot_].v; }
    int open_band() const { return open_[pivot_]; }

private:
    struct Rows : ListModel {
        std::vector<ERow> v;
        int count() const override { return (int)v.size(); }
        void fill(int, Row&) const override {}
        uint64_t key(int row, int) const override;
        bool find(uint64_t key, int& row, int& col) const override;
    };
    struct Swap {
        std::string shown, next;
        int64_t at = -1;
    };

    void build(int p, int64_t now);
    bool step_value(int delta, bool coarse, int64_t now);
    void begin_edit();
    void revert(int64_t now);
    void activate(int64_t now);
    void draw_content(Canvas& c, int64_t now, bool hide_focus);
    void draw_motion(Canvas& c, int64_t now);
    bool draw_row(Canvas& c, int p, int i, int top, int64_t now, bool focused);
    fx enter_of(int p, int row, int64_t now) const;
    fx swap_alpha(uint64_t key, int64_t now) const;
    Rect content_rect() const;

    Fonts& fonts_;
    EqStore* store_ = nullptr;
    Chrome chrome_;
    PivotMotion motion_;
    Surface scratch_;
    Rows rows_[kEqOutputs];
    ListView panes_[kEqOutputs];
    int open_[kEqOutputs] = {-1, -1};
    int pivot_ = 0, from_pivot_ = 0;
    uint32_t rev_ = 0;
    std::vector<std::pair<uint64_t, Swap>> swaps_;
    int64_t enter_at_ = -1;
    int enter_from_ = -1, enter_to_ = -1;
    bool editing_ = false;
    uint64_t edit_key_ = 0;
    EqSnap edit_;
    bool dirty_ = true, retry_ = false;
    int64_t drawn_at_ = -1;
    pos64 drawn_off_ = 0;
    bool touch_list_ = false, touch_down_ = false;
    fx touch_x_ = 0, touch_y_ = 0;
};

}
