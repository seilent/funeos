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

class EqPane {
public:
    enum class Act { None, Changed, Tap, Delete, Rename, Band, BandAdded, Import, Pick, Export, Update, Reset };
    struct ERow {
        enum Kind { Profile, Preamp, Band, Sub, Mode, Preset, Auto, Gain, AddBand, RemoveBand, SavePreset, DeletePreset, RenamePreset, Import, ExportPreset, Output, EarStage, UserStage, On, Headroom, Peak, UpdatePreset, ResetCustom } kind = Profile;
        int band = -1;
        EqField field = EqField::Type;
        std::string title, value, path;
    };

    explicit EqPane(Fonts& f) : fonts_(f) {}
    void start();
    void open(EqStore* store, int output, int64_t now);
    void set_stages(bool on) { stages_ = on; }
    int stage() const { return output_ >= kEqOutputs; }
    void sync(int64_t now, bool frame = true);
    bool enter_build(int64_t now, bool held = false, bool land = false);
    void close(int64_t now);
    void land() { stage_at_ = -1; }
    bool staging(int64_t at) const;
    void reset(int64_t now);
    void confirm();
    bool cancel(int64_t now);
    void revert(int64_t now);
    bool step_value(int delta, bool coarse, int64_t now);
    bool value_row(ERow& r) const;
    bool value_of(const ERow& r, int& value) const;
    bool apply(const ERow& r, int value, int64_t now);
    std::vector<ERow> band_items(int band) const;
    bool has_band(int band) const;
    int type_of(int band) const;
    int focus_band() const;
    bool begin_field(const ERow& r);
    bool field_step(int delta, bool coarse, int64_t now);
    bool field_set(int value, int64_t now);
    void apply_field() { field_on_ = false; }
    bool end_field(int64_t now);
    const ERow* field() const { return field_on_ ? &field_row_ : nullptr; }
    bool begin_pick();
    bool flip(int64_t now);
    bool pick_short() const;
    std::vector<std::string> pick_words(int& current, std::vector<bool>& mixed) const;
    bool pick_set(int i, int64_t now);
    void keep_pick(bool cut)
    {
        pick_on_ = false;
        if (cut && enter_held_) {
            enter_held_ = false;
            end_change();
            dirty_ = true;
        }
    }
    bool end_pick(int64_t now);
    bool let_go()
    {
        bool open = editing_ || field_on_ || pick_on_;
        if (editing_)
            confirm();
        apply_field();
        if (pick_on_)
            keep_pick(true);
        return open;
    }
    std::string pick_title() const;
    Act event(const Event& e, int64_t now);
    bool draw_content(Canvas& c, int64_t now, bool hide_focus);
    void set_parts(bool on)
    {
        parts_ = on;
        if (!on && !row_dirt_.empty()) {
            row_dirt_.clear();
            dirty_ = true;
        }
    }
    bool parts_owed() const { return !row_dirt_.empty(); }
    void parts_take(HeldRows& out)
    {
        dirt_rects(row_dirt_, out);
        row_dirt_.clear();
    }
    void under_done();
    bool under_dirt(uint32_t gens, HeldRows& out) const;
    bool animating(int64_t now, int64_t drawn_at) const;
    bool in_motion(int64_t now, int64_t drawn_at) const;
    bool held(int64_t now, int64_t drawn_at, HeldRows& out) const;
    Thumb thumb(int64_t now) const;
    void land_rows();
    void ready_rows() { enter_ready_ = enter_held_; }
    void run_rows(int64_t now);
    enum class Pose : uint8_t { Live, Start, End };
    struct RowShot {
        enum class From : uint8_t { Old, New, Own } from = From::Old;
        int row = -1, y0 = 0, y = 0, h = 0, dx = 0, split = 0, ta = 0, va = 0;
        bool bright = false;
    };
    void set_pose(Pose p) { pose_ = p; }
    bool changing() const { return enter_at_ >= 0; }
    bool rows_held() const { return enter_held_; }
    uint32_t change_seq() const { return change_seq_; }
    int start_view() const { return enter_held_ ? list_.view_px() - start_dv_ : start_view_; }
    void serve_rows(bool on) { served_ = on; }
    void start_rows(int64_t now);
    void late_rows(int64_t ms);
    void rows_seen() { dirty_ = false; }
    void rows_drop();
    bool rows_fit() const { return old_.size() == rows_.v.size(); }
    uint64_t rows_sig() const;
    bool glow_live(int64_t now) const { return glow_.live(now) || back_glow_.live(now); }
    bool row_glows(int row, int64_t now, int& dy) const;
    bool rows_over(int64_t now) const
    {
        return enter_at_ >= 0 && !enter_held_ && change_ms(now) >= end_ && !(landed_ && list_.focus_moving(now));
    }
    void end_rows() { end_change(); }
    RowShot::From row_from(int row, Rect area, int64_t now, bool& bright) const;
    void row_shots(std::vector<RowShot>& out, Rect area, int64_t now) const;
    void row_olds(std::vector<Rect>& out, Rect area, int64_t now) const;
    void row_news(std::vector<Rect>& out, Rect area, int64_t now) const;
    uint64_t row_fresh(std::vector<Rect>& out) const;
    void start_bright(std::vector<Rect>& out) const;
    bool touch_held() const { return touch_down_ && !touch_list_; }
    bool follows() const
    {
        return stale() && !plain_ && !list_.pressed() && !touch_down_ && !list_.scroll().flinging() &&
               !(served_ && enter_at_ >= 0 && store_->rev() == seen_rev_ && store_->levels_rev() == seen_levels_);
    }
    bool settled() const { return !list_.moving() && !list_.pressed() && !touch_down_; }
    bool still(int64_t now) const
    {
        return !list_.moving() && !list_.pressed() && (lit_.row < 0 || lit_.until <= now);
    }
    bool pressed_item() const { return touch_list_ && list_.pressed_row() >= 0; }
    bool rename_pressed() const
    {
        int r = touch_list_ ? list_.pressed_row() : -1;
        return r >= 0 && r < (int)rows_.v.size() && rows_.v[(size_t)r].kind == ERow::RenamePreset;
    }
    void drop_touch()
    {
        touch_list_ = touch_down_ = false;
        lit_.up();
        press_dirty_ = glow_.off() || press_dirty_;
    }
    void cancel_touch();
    void key_down(int64_t now);
    void key_up();
    int64_t press_due(int64_t now) const { return glow_.due(now); }
    bool press_stale(int64_t now) const
    {
        return press_dirty_ || glow_.moving(now) || back_glow_.moving(now) || lit_.on(lit_.row, now) != lit_drawn_;
    }
    bool rest_busy(int64_t now, int64_t drawn_at) const;
    bool stage_fading(int64_t now) const;
    bool stage_row(int i) const;
    void stage_stood(int64_t now);
    void stage_go(int64_t now);
    bool stage_seen(int64_t drawn_at) const { return drawn_at > stage_at_; }
    void stage_taken() { stage_drawn_ = false; }
    void mark(int64_t now);
    int focus_row() const { return list_.focus_row(); }
    bool focus_moving(int64_t now) const { return list_.focus_moving(now); }
    int prev_row() const { return list_.prev_row(); }
    PressGlow& glow_at(int k) { return k ? back_glow_ : glow_; }
    bool lit_on(int row, int64_t now) const { return lit_.on(row, now); }
    int lit_row(int64_t now) const { return lit_.on(lit_.row, now) ? lit_.row : -1; }
    fx row_alpha(int row, int64_t now, fx focused, fx other) const { return list_.row_alpha(row, now, focused, other); }
    Rect row_rect(int i, int pad) const { return list_.row_rect(i, pad); }
    int row_px(int i) const { return list_.row_px(i); }
    int row_count() const { return (int)rows_.v.size(); }
    uint32_t gen() const { return list_.gen(); }
    Rect body() const;
    fx row_dim(int i, int64_t now) const;
    fx row_dim_end(int i) const;
    uint64_t row_stamp(int i) const;
    uint64_t shape() const { return stamp_mix({shape_, (uint64_t)(uint32_t)list_.pitch()}); }
    uint64_t lift_stamp(int i) const;
    bool lifts(int i) const;
    bool lift_ahead(int i) const;
    void row_parts(int i, int top, SettingsParts& p, const LineBox& box = {}) const;
    void rows_rest(int64_t now);
    void press_rows(int64_t now, HeldRows& out) const;
    void timed_rows(HeldRows& out, int64_t now) const;
    void set_rest_step(int row, bool, bool lit, int hide)
    {
        step_row_ = row;
        step_lit_ = lit;
        hide_whole_ = hide;
    }
    void set_step_full(bool on) { step_full_ = on; }
    void set_rest(bool on)
    {
        rest_ = on;
        list_.set_rest(on);
    }
    void set_lift(bool on) { lift_ = on; }
    void to_top(int64_t now)
    {
        if (list_.to_top(now))
            dirty_ = true;
    }
    bool dirty() const { return dirty_ || press_dirty_; }
    bool content_dirty() const { return dirty_; }
    void drawn()
    {
        dirty_ = press_dirty_ = false;
        row_dirt_.clear();
    }
    bool editing() const { return editing_; }
    bool stale() const { return store_ && (store_->rev() != rev_ || store_->levels_rev() != levels_rev_); }
    const std::string& peak_line() const { return peak_line_; }
    int output() const { return output_; }
    fx touch_x() const { return touch_x_; }
    fx touch_y() const { return touch_y_; }
    ListView& list() { return list_; }
    const ListView& list() const { return list_; }
    const std::vector<ERow>& rows() const { return rows_.v; }

private:
    struct Rows : ListModel {
        std::vector<ERow> v;
        int count() const override { return (int)v.size(); }
        void fill(int, Row&) const override {}
        uint64_t key(int row, int) const override;
        bool find(uint64_t key, int& row, int& col) const override;
    };

    struct RowDirt {
        int row = 0;
        ERow was;
    };

    void build(int64_t now, uint64_t focus = 0, bool held = false);
    void restamp(int i, bool part, const ERow& was);
    const ERow& rest_row(int i) const;
    Rect value_part(const ERow& was, const ERow& r) const;
    void dirt_rects(const std::vector<RowDirt>& dirt, HeldRows& out) const;
    uint64_t set_sig() const;
    bool same_store() const;
    bool calm(int64_t now) const;
    bool other_stage(const ERow& r) const
    {
        return (r.kind == ERow::EarStage && output_ < kEqOutputs) ||
               (r.kind == ERow::UserStage && output_ >= kEqOutputs);
    }
    struct Look {
        fx in = kOne, x = 0;
    };
    struct Step {
        uint64_t key = 0;
        int at = 0;
        Look from;
    };
    struct Fade {
        enum How { Rise, Hold, Fall, Drop } how = Fall;
        uint64_t key = 0;
        fx from = 0;
        int64_t since = 0;
        int at = 0;
    };
    struct Drawn {
        ERow row;
        int top = 0, h = 0;
        fx mix = 0, title = 0;
        Look look;
        Step step;
        uint64_t stamp = 0;
        bool rest = false;
        bool lit() const { return mix > 0 || title > 0; }
    };
    struct Was {
        std::vector<uint64_t> keys;
        uint64_t focus = 0;
        std::vector<Drawn> rows;
        Thumb thumb;
        int view = 0;
    };
    struct Old {
        bool had = false, rest = false, lit = false;
        uint64_t stamp = 0;
        bool bright() const { return rest || lit; }
    };

    void begin_edit();
    Act activate(int64_t now);
    bool resize(bool add, int64_t now);
    Was was_rows(int64_t now) const;
    void take_scroll(Was& was);
    bool enter_new(Was& was, int64_t now);
    int change_ms(int64_t now) const;
    const Step* step_of(int row) const;
    Look look_of(int row, int64_t now) const;
    Look left_of(const Drawn& d, int64_t now) const;
    int drift(int row, int64_t now) const;
    fx mix_of(int row, int64_t now) const;
    int drawn_row(fx y, int64_t now) const;
    void end_change();
    void land_change(int64_t now);
    int old_y(int row) const;
    bool draw_start(Canvas& c) const;
    bool draw_row(Canvas& c, int i, int top, int64_t now, bool focused);
    struct Geo {
        static constexpr int kLines = (int)(tok::textLines >> kFxBits);
        std::vector<std::string> tl;
        TextStyle ts, vs;
        std::string lines[kLines];
        int x64 = 0, right64 = 0, tbase = 0, tpitch = 0, base = 0, slot_x = 0, h = 0;
        int bases[kLines] = {};
        Rect gc;
    };
    void geo(const ERow& r, int top, int shift, bool edit, Geo& g) const;
    bool draw_text(Canvas& c, const ERow& r, const Geo& g, int top, fx ta, fx va, bool edit) const;
    bool draw_leave(Canvas& c, const Drawn& d, int64_t now) const;
    fx dim_of(const ERow& r, int64_t now) const;
    fx dim_end(const ERow& r) const;
    void touch_rows(HeldRows& out, int64_t now) const;

    Fonts& fonts_;
    EqStore* store_ = nullptr;
    int output_ = 0;
    bool stages_ = false;
    Rows rows_;
    ListView list_;
    uint32_t rev_ = 0, levels_rev_ = 0, seen_rev_ = 0, seen_levels_ = 0;
    uint64_t shape_ = 0, set_sig_ = 0;
    std::vector<uint64_t> stamps_;
    std::string peak_line_;
    int64_t enter_at_ = -1, stage_at_ = -1, stage_stood_ = -1;
    bool enter_held_ = false, enter_ready_ = false;
    int out_ = 0, end_ = 0;
    std::vector<Step> enter_;
    std::vector<Drawn> leave_;
    std::vector<Fade> fade_;
    std::vector<int> move_;
    std::vector<Old> old_;
    int start_dv_ = 0, start_view_ = 0;
    uint32_t change_seq_ = 0;
    Pose pose_ = Pose::Live;
    bool served_ = false, landed_ = false, plain_ = false;
    Thumb was_thumb_;
    bool editing_ = false;
    uint64_t edit_key_ = 0;
    EqSnap edit_, field_snap_;
    ERow field_row_, pick_row_;
    bool field_on_ = false, pick_on_ = false, pick_moved_ = false;
    std::vector<std::pair<std::string, std::string>> pick_choices_;
    bool dirty_ = true;
    bool touch_list_ = false, touch_down_ = false;
    LitRow lit_;
    PressGlow glow_, back_glow_;
    bool key_glow_ = false, rest_ = false, lift_ = false, press_dirty_ = false, step_lit_ = false, lit_drawn_ = false;
    bool stage_drawn_ = false, step_full_ = false;
    int step_row_ = -1, hide_whole_ = -1;
    HeldRows rows_drawn_;
    std::vector<RowDirt> row_dirt_, under_dirt_;
    bool parts_ = false, under_whole_ = true, under_edit_ = false;
    uint32_t under_gen_ = 0;
    int under_focus_ = -1;
    fx touch_x_ = 0, touch_y_ = 0;
};

}
