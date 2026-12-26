#pragma once
#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

#include "../core/event.h"
#include "../core/press.h"
#include "../core/scroll.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/glyph.h"
#include "frame.h"

namespace fd {

class ClockPicker {
public:
    enum class Kind : uint8_t { Date, Time };
    enum class Act : uint8_t { None, Done, Cancel };
    enum Slot { Done, Cancel, kSlots };
    static constexpr int kCols = 3, kReach = 3;

    void open(Kind k, const std::tm& at, bool h12, bool keys, int64_t now);
    void drop();
    bool shown() const { return shown_; }
    Kind kind() const { return kind_; }
    bool changed() const;
    std::tm apply(std::tm wall) const;
    int at(int i) const { return value(i); }
    int least(int i) const { return lo(i); }
    int most(int i) const { return hi(i); }
    void put(int i, int v) { set_value(i, v); }
    void nudge(int i, int d) { select(i, d); }
    int cols() const { return n_; }
    int expanded() const { return open_; }
    int pressed() const { return slot_; }
    Act event(const Event& e, int64_t now);
    void cut(int64_t now);
    void key_step(int d, int64_t now);
    void key_col(int d, int64_t now);
    void tick(int64_t now);
    bool moving(int64_t now) const;
    bool stale(int64_t now) const { return moving(now) || moving(drawn_) || owed_ || !(style_ == look()); }
    void render(Canvas& c, Fonts& f, GlyphCache& g, int64_t now);
    enum Sheet { Page, Text, kSheets };
    static constexpr int kRing = 2 * kReach + 2, kShown = 2 * kReach, kQuads = 1 + kSlots + 2 * kCols * kShown;
    struct Quad {
        Sheet sheet = Page;
        Rect src;
        int x = 0, y = 0, a = 256;
        bool up = true;
    };
    void sheet_sync(Fonts& f, GlyphCache& g, int64_t now);
    Layer* sheet(int k) const { return sheets_[k].px.get(); }
    const DamageLog& sheet_log(int k) const { return sheets_[k].log; }
    uint32_t sheet_ver(int k) const { return sheets_[k].ver; }
    uint32_t sheet_from(int k) const { return sheets_[k].from; }
    Rect sheet_ground() const { return lay_.ground; }
    int sheet_quads(uint32_t text, bool opening, int64_t now, Quad* out) const;
    int rising() const { return rise_; }
    bool rise_ready(uint32_t text, int64_t now) const;
    void rise(bool wait, int64_t now);
    int col_at(fx x, fx y) const;
    int item_at(int col, fx y, int64_t now) const;
    int slot_at(fx x, fx y) const;
    Rect item_rect(int col, int k, int64_t now) const;
    Rect slot_rect(int s) const;
    std::string number(int col, int k) const;
    bool center(int col, int k, int64_t now, fx& x, fx& y) const;
    void slot_center(int s, fx& x, fx& y) const;
    static void icons(std::vector<Icon>& out);
    static void press_icons(std::vector<Icon>& out);
#if FD_DEVCTL
    bool held_item(int64_t now, int& col, int& k) const;
#endif

private:
    enum class Type : uint8_t { Year, Month, Day, Hour, Hour12, Minute, Half };
    enum class Ease : uint8_t { Linear, Out, InOut, Flick };
    struct Glide {
        fx from = 0, to = 0, k = 0;
        int64_t t0 = 0;
        int ms = 0;
        Ease ease = Ease::Linear;
        fx at(int64_t now) const;
        bool done(int64_t now) const { return ms <= 0 || now - t0 >= ms; }
    };
    struct Col {
        Type type = Type::Year;
        Glide g;
        fx target = 0;
        bool expanded = false, settle = false;
        Tween fade;
        int step = 0;
    };
    struct Style {
        uint32_t scheme = 0, accent = 0;
        bool off = false;
        bool operator==(const Style& o) const
        {
            return scheme == o.scheme && accent == o.accent && off == o.off;
        }
    };

    int lo(int i) const;
    int hi(int i) const;
    bool wraps(int i) const;
    int value(int i) const;
    void set_value(int i, int v);
    bool has(int i, int k) const;
    int moved(int i, int k) const;
    int select(int i, int k);
    bool span(int i, fx& a, fx& b) const;
    void glide(int i, fx from, fx to, int ms, Ease e, int64_t now);
    void snap(int i, int64_t now);
    void flick(int i, int64_t v, int64_t now);
    void tap(int i, fx y, int64_t now);
    void expand(int i, int64_t now);
    void collapse(int i, int64_t now);
    bool chosen(int i, int64_t now) const;
    fx col_x(int i) const;
    fx mid_y() const;
    Rect col_clip(int i) const;
    std::string name(int i, int k) const;
    static Style look();
    const char* title() const { return kind_ == Kind::Date ? "CHOOSE DATE" : "CHOOSE TIME"; }
    void set_top(Fonts& f);
    void draw_col(Canvas& c, Fonts& f, int i, int64_t now);
    void draw_box(Canvas& c, Rect64 t, bool sel, int a) const;
    void draw_text(Canvas& c, Fonts& f, const std::string& num, const std::string& word, int x64, int bottom,
                   int a) const;
    void draw_slot(Canvas& c, GlyphCache& g, int s, int cx, int cy, fx lit) const;
    void draw_band(Canvas& c, GlyphCache& g, int64_t now);
    struct SheetBuf {
        std::unique_ptr<Layer> px;
        DamageLog log;
        uint32_t ver = 0, from = 0;
    };
    struct Cell {
        int n = 0;
        bool on = false;
        std::string num, word;
        uint32_t since = 0;
    };
    struct Lay {
        Rect title, ground, box[2], slot[kSlots], seed;
        int side = 0, inset = 0, cw = 0, ch = 0, rows = 0, w = 0, h = 0;
    };
    void sheet_lay(Fonts& f, GlyphCache& g);
    void sheet_page(Fonts& f, GlyphCache& g, bool fresh, int64_t now);
    Rect cell_rect(int i, int row) const;
    void draw_cell(Canvas& c, Fonts& f, Rect r, const std::string& num, const std::string& word) const;
    bool tile_at(int i, int k, int64_t now, Rect& tile, Rect& seen) const;
    Cell& cell(int i, int k) { return cells_[i][ring_row(i, k)]; }
    const Cell& cell(int i, int k) const { return cells_[i][ring_row(i, k)]; }
    int ring_row(int i, int k) const;
    bool cell_up(int i, int k, uint32_t text) const;
    bool seeded(int i, int k) const;
    void sheet_step(int k, const Rect* parts, int n);

    Kind kind_ = Kind::Date;
    bool shown_ = false;
    std::tm from_{}, pick_{};
    Col cols_[kCols];
    int n_ = 0, open_ = -1;
    int touch_ = -1, slot_ = -1;
    bool down_ = false, drag_ = false, locked_ = false;
    fx x0_ = 0, y0_ = 0, last_y_ = 0, top_ = 0;
    Velocity vel_;
    PressSlots press_;
    int64_t drawn_ = 0;
    Style style_;
    bool owed_ = false;
    SheetBuf sheets_[kSheets];
    Lay lay_;
    Cell cells_[kCols][kRing];
    std::string seed_num_[kCols], seed_word_[kCols];
    fx lit_[kSlots] = {};
    int rise_ = -1;
};

}
