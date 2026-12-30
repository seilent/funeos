#pragma once
#include <algorithm>
#include <functional>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../core/event.h"
#include "../core/fx.h"
#include "../core/gesture.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/glyph.h"
#include "../gfx/wrap.h"
#include "list.h"
#include "palette.h"
#include "roles.h"
#include "scrollbar.h"

namespace fd {

bool draw_clipped(Canvas& c, Fonts& f, const TextStyle& st, const std::string& s, int x64, int base, int a, Rect clip,
                  const Zoom& z, uint32_t color);
bool draw_run(Canvas& c, Fonts& f, const GlyphRun& r, int x64, int base, int a, Rect clip, uint32_t rgb);
int loop_dir(int from, int to, int n);

struct ChromePart {
    int dx64 = 0, dy = 0;
    fx alpha = kOne;
    bool hidden = false;
};

struct StripLabel {
    int i = 0, row = 0, x64 = 0, base = 0;
    Rect screen, strip;
};

class Chrome {
public:
    void measure(Fonts& f, const char* word, std::vector<const char*> pivots, bool deep = false);
    int pivots() const { return (int)names_.size(); }
    const char* name(int i) const { return names_[i]; }
    int active() const { return active_; }
    void set_active(int i)
    {
        active_ = from_active_ = i;
        from_slot_ = 0;
        at_ = -1000000;
    }
    void switch_to(int i, int64_t now, int dir = 0);
    int from_slot_for(int i, int dir) const;
    int step(int d) const;
    bool shown(int i) const { return deep(i) == deep(active_); }
    bool moving(int64_t now) const;
    void set_apart(bool on) { apart_ = on; }
    bool repaints(int64_t now) const { return !apart_ && moving(now); }
    void land() { at_ = -1000000; }
    void shift(int64_t d) { at_ += d; }
    int header_w64() const { return header_w64_[(int)case_]; }
    int header_x64() const;
    int header_base() const;
    void set_header_look(fx x, fx alpha)
    {
        header_x_ = x;
        header_alpha_ = alpha;
    }
    fx header_alpha() const { return header_alpha_; }
    void set_row_case(Case c) { case_ = c; }
    void set_row_weight(Weight w) { weight_ = w; }
    TextStyle header_style() const;
    const std::string& word() const { return word_; }
    int pivot_x64(int i) const;
    int pivot_w64(int i) const { return w64_[i == active_][(size_t)i]; }
    bool draw(Canvas& c, Fonts& f, int64_t now) const;
    int pivot_hit(fx x, fx y) const;
    bool header_hit(fx x, fx y) const;
#if FD_DEVCTL
    Rect rect_of(int part) const
    {
        if (part == kHeader) {
            int hx = header_x64();
            return {(hx + 63) >> 6, 0, (hx + header_w64() + 63) >> 6, -fx_floor(-to_px(kept_u(tok::headerBand)))};
        }
        if (part < 0 || part >= pivots() || !shown(part))
            return {};
        int x0 = pivot_x64(part), x1 = x0 + w64_[part == active_][(size_t)part];
        return {(x0 + 63) >> 6, -fx_floor(-to_px(tok::pivotTop)), (x1 + 63) >> 6, -fx_floor(-to_px(tok::pivotBottom))};
    }
#endif
    void set_header_part(const ChromePart& p) { header_part_ = p; }
    void set_pivot_part(int i, const ChromePart& p)
    {
        if (i >= 0 && i < (int)pivot_parts_.size())
            pivot_parts_[(size_t)i] = p;
    }
    void clear_parts();
    static constexpr int kHeader = -1, kNoPress = -2;
    void press(int part)
    {
        press_ = part;
        up_ = false;
    }
    void lift()
    {
        up_ = true;
        press_at_ = at_;
    }
    void drop()
    {
        if (!up_)
            clear();
    }
    void clear()
    {
        press_ = kNoPress;
        up_ = false;
    }
    void settle() { press_at_ = at_; }
    int pressed() const { return press_; }
    bool lifted() const { return up_; }
    bool lit(int part, int64_t now) const
    {
        return press_ == part && (part == kHeader || !up_ || (at_ == press_at_ && moving(now)));
    }
    Rect press_rect(int part) const;
    Rect label_band() const;
    Rect letters() const;
    static constexpr int kStripW = 2 * (kPortraitW - 1) + 2, kMaxLabels = 16;
    int strip_labels(int layout, int travel, StripLabel* out, int cap) const;
    int strip_rows(int layout, int travel) const;
    bool paint_strip(Canvas& c, Fonts& f, int layout, int travel, int row, int ox, int oy, int a) const;
    bool paint_header(Canvas& c, Fonts& f, int ox, int oy, int a) const;
    static Rect header_band() { return Rect{0, 0, kPortraitW, std_px(tok::pivotTop)}; }
    static int strip_h_max();
    int strip_shift(int64_t now) const { return shift64(now) >> 6; }
    int travel_at(int layout, int from_slot) const;
    int strip_travel_at(int layout, int from_slot) const;
    fx label_alpha(int i, int64_t now) const;
    fx header_look(int64_t now) const { return lit(kHeader, now) ? tok::alpha_full : header_alpha_; }
    uint64_t strip_stamp(int layout, int travel) const;
    uint64_t header_stamp() const;
    int from_slot() const { return from_slot_; }

private:
    std::string word_;
    std::vector<const char*> names_;
    ChromePart header_part_;
    std::vector<ChromePart> pivot_parts_;
    std::vector<int> w64_[2], std64_[2];
    std::vector<std::pair<int, int>> ink_[2], std_ink_[2];
    int band_[2][2] = {}, ink_top_ = 0;
    fx gap(int k) const { return gap(k, active_); }
    fx gap(int k, int act) const;
    fx label_on(int i, int64_t now) const;
    int shift64(int64_t now) const;
    int std_pos64(int i) const;
    int std_row64(int64_t now) const;
    int header_x64(int std_row) const;

    static_assert((int)Case::Mixed == 2, "one header width per case");
    int header_w64_[3] = {}, header_px_[3] = {}, header_lift_[3] = {}, header_std_px_ = 0;
    std::pair<int, int> header_ink_[3];
    Case case_ = role::pageHeader.tcase;
    Weight weight_ = role::pageHeader.weight;
    fx header_x_ = tok::page_headerX, header_alpha_ = role::pageHeader.alpha;
    bool deep(int i) const { return deep_ && i == pivots() - 1; }
    int loop(int act) const { return !deep_ ? pivots() : deep(act) ? 2 : pivots() - 1; }
    int last_slot(int act) const { return deep(act) ? 0 : loop(act) - 1; }
    int slot_label(int slot, int act) const;
    int slot_gap64(int slot, int act) const;
    int slot_pos64(int slot, int act) const;
    int active_ = 0, from_active_ = 0, from_slot_ = 0;
    int64_t at_ = -1000000, press_at_ = -1000000;
    int press_ = kNoPress;
    bool up_ = false, apart_ = false, deep_ = false;
};

uint64_t stamp_mix(std::initializer_list<uint64_t> parts);
uint64_t stamp_text(uint64_t h, const std::string& s);

struct PaneExtent;

struct PaneGround {
    enum class Kind : uint8_t { None, Page, Flat };
    Kind kind = Kind::None;
    Scheme scheme = Scheme::Dark;
    uint32_t rgb = 0;

    static PaneGround page(Scheme s) { return {Kind::Page, s, 0}; }
    static PaneGround flat(uint32_t rgb) { return {Kind::Flat, Scheme::Dark, rgb}; }
};

class PivotMotion {
public:
    static constexpr int kRows = 64;

    void set_panes(Surface in, Surface out)
    {
        in_ = home_in_ = in;
        out_ = home_out_ = out.px ? out : in;
        in_ser_ = out_ser_ = 0;
    }
    void set_views(Surface in, Surface out);
    void canonical() { set_views(home_in_, home_out_); }
    bool canonical_views() const { return in_.px == home_in_.px && out_.px == home_out_.px; }
    const Surface& in() const { return in_; }
    const Surface& out() const { return out_; }
    const Surface& shown(int64_t now) const { return entering(now) ? in_ : out_; }
    static void set_period(int64_t ns);
    uint32_t run() const { return run_; }
    uint32_t in_ser() const { return in_ser_; }
    Rect last_band() const { return last_band_; }
    uint32_t out_ser() const { return out_ser_; }
    bool split() const { return out_.px != in_.px; }
    static void planes_written();
    void prepare(uint64_t stamp);
    bool prepared() const { return out_ready_; }
    bool prepared(uint64_t stamp) const;
    void restamp(uint64_t stamp)
    {
        if (out_ready_)
            out_stamp_ = stamp;
    }
    void drag(fx dx)
    {
        if (!drag_) {
            run_ = next_run();
            kept_ = false;
        }
        drag_ = true;
        at_ = back_ = -1;
        off_ = dx;
    }
    bool dragging() const { return drag_; }
    int64_t started() const { return at_; }
    void shift(int64_t d)
    {
        if (at_ >= 0)
            at_ += d;
    }
    fx offset() const { return off_; }
    void begin(int64_t now, int dir, fx from = 0);
    void release(int64_t now);
    void end();
    bool active(int64_t now) const;
    bool switching(int64_t now) const { return at_ >= 0 && active(now); }
    bool entering(int64_t now) const;
    bool lands(const Event& e, int64_t now) const
    {
        return active(now) && e.kind != Ev::TouchMove && e.kind != Ev::TouchUp;
    }
    Rect in_band(Rect area, int64_t now, uint64_t stamp);
    Rect in_band(Rect area, int64_t now, uint64_t stamp, const ListView& v,
                 const std::function<uint64_t(int)>& art);
    void band_done(Rect band, Rect area, bool ok);
    bool in_ready() const { return in_ready_; }
    bool in_current() const { return in_current_; }
    void serve() { served_ = true; }
    bool take_serve()
    {
        kept_ = kept_ || served_;
        return std::exchange(served_, false);
    }
    bool kept() const { return kept_; }
    int64_t out_frames(int64_t now) const;
    void restage()
    {
        in_done_ = 0;
        in_ready_ = in_final_ = kept_ = false;
        wrote(true);
    }
    fx alpha(int64_t now) const;
    int dx(int64_t now) const;
    Thumb thumb(const Thumb& out, const Thumb& in, int64_t now) const;
    void compose(Canvas& c, Rect area, pos64 top, const std::vector<fx>& tops, const std::vector<fx>& heights,
                 pos64 off, int first, int last, int64_t now, PaneGround ground = {}) const;
    void compose(Canvas& c, Rect area, const Rect* rows, int n, int64_t now, PaneGround ground = {}) const;
    static Rect row_rect(Rect clip, pos64 y, fx h) { return row_rect(clip, 0, y, h); }
    static Rect row_rect(Rect clip, int view, pos64 y, fx h);
    template <class Fn>
    void rows(Rect area, pos64 top, const ListView& v, pos64 off, int first, int last, Fn&& fn) const
    {
        int view = px64(top - off);
        for (int r = first; r <= last; r++)
            fn(row_rect(area, view, v.row_top(r), (fx)v.row_h(r)));
    }
    template <class Fn>
    void rows(Rect area, pos64 top, const std::vector<fx>& tops, const std::vector<fx>& heights, pos64 off, int first,
              int last, Fn&& fn) const
    {
        int view = px64(top - off);
        for (int r = first; r <= last; r++)
            fn(row_rect(area, view, tops[(size_t)r], heights[(size_t)r]));
    }
    static void set_extent_room(size_t bytes);
    void set_plain_band(bool on) { plain_ = on; }
    uint32_t band_rows() const { return band_rows_; }
    uint32_t ground_rows() const { return ground_rows_; }
    uint32_t extent_scans() const { return extent_scans_; }

private:
    void wrote(bool in);
    const Pix* fill_ground(const Canvas& c, Rect clip, PaneGround ground, Pix* g) const;
    const PaneExtent* extents(const Surface& s, bool in, Rect b, const Pix* g) const;
    void blend_row(Canvas& c, Rect b, int64_t now, const Pix* g) const;
    static uint32_t next_run();

    Surface in_, out_, home_in_, home_out_;
    Rect last_band_;
    int64_t at_ = -1, back_ = -1;
    int dir_ = 1, in_done_ = 0;
    fx off_ = 0, from_ = 0;
    uint64_t out_stamp_ = 0, in_stamp_ = 0;
    std::vector<uint64_t> in_rows_;
    uint32_t in_ser_ = 0, out_ser_ = 0, run_ = 0, out_planes_ = 0;
    mutable uint32_t band_rows_ = 0, ground_rows_ = 0, extent_scans_ = 0;
    bool drag_ = false, in_ready_ = false, in_final_ = false, out_ready_ = false, plain_ = false,
         served_ = false, kept_ = false, in_current_ = true;
};

int row_title_x64(Fonts& f, const Row& r, bool ring);
int collection_ring_base(int top, const TextStyle& name);
int list_row_base(Fonts& f, const Row& r, int top, const TextStyle& name);
int row_thumbs_top(const Row& r, int top);
int row_thumbs_x(Fonts& f, const Row& r);
Rect divider_tile(Fonts& f, const Row& r, int top, int* w64 = nullptr);
struct RingAt {
    int d = 0, stroke = 0, cx = 0, cy = 0, arc = 0;
    Rect clip;
};
RingAt list_ring_at(const Row& r, int top, bool focused, int left = 0);
int caption_base(Fonts& f, const Cell& cell, Rect t);
bool draw_caption(Canvas& c, Fonts& f, const Cell& cell, Rect t, bool focused);
void list_row_lines(Fonts& f, const Row& r, RowLines& out, size_t most = (size_t)kRowLines);
void track_row_line(Fonts& f, int row, const Row& r, RowLines& out);
void fit_label_path(Fonts& f, Row& r);
bool draw_label_row(Canvas& c, Fonts& f, const Row& r, int top);
Rect list_primary_run(Fonts& f, const Row& r, int top, bool ring, int left, GlowText& t);
Rect list_primary_lines(Fonts& f, const Row& r, int top, bool ring, int left, std::vector<GlowText>& t, size_t& n);
bool list_glow_text(Fonts& f, const Row& r, int top, bool ring, int left, GlowText& t, Rect& clip);
size_t list_glow_lines(Fonts& f, const Row& r, int top, bool ring, int left, std::vector<GlowText>& t, Rect& clip);
Rect line_ink_box(Fonts& f, const TextStyle& st, const std::string& s, int x64, int base, bool* whole = nullptr);
Rect line_ink_box(Fonts& f, const GlowText& t, bool* whole = nullptr);
struct LineEdge {
    int up = 0, down = 0;
    bool whole = false;
};
LineEdge line_edge(Fonts& f, const TextStyle& st, const char* s);
class LineEdges {
public:
    const LineEdge& at(Fonts& f, const TextStyle& st, const char* s) const;

private:
    mutable std::string s_;
    mutable int px_ = 0;
    mutable Weight weight_ = Weight::Regular;
    mutable uint32_t landed_ = 0;
    mutable LineEdge e_;
};
void search_glow_text(Fonts& f, const std::string& q, int top, fx l, fx r, GlowText& t, Rect& clip);
bool focus_binary(const Row& r);
bool draw_list_row(Canvas& c, Fonts& f, GlyphCache* g, const Row& r, int top, fx primary_alpha, bool focused = false,
                   PressGlow* glow = nullptr, int64_t now = 0, bool focus_shown = false, int left = 0);
void search_box_frame(Canvas& c, Rect box, uint32_t rgb);
bool draw_search_box(Canvas& c, Fonts& f, const std::string& q, int top, fx l, fx r, fx a, PressGlow* g, int64_t now,
                     bool hide);
void warm_search_box(const std::string& query, std::vector<WarmText>& out);
bool list_row_word(Fonts& f, ListView& v, int row, std::string& text, TextStyle& st, fx& x, fx& base, fx& look,
                   int* cut = nullptr);
void warm_list_row(const Row& r, std::vector<WarmText>& out);
std::vector<std::string> settings_value_lines(Fonts& f, const Role& role, const std::string& title,
                                              const std::string& value, bool editable = true, bool mixed = false,
                                              size_t most = 2);
std::vector<std::string> settings_value_shown(Fonts& f, const Role& role, const std::string& title,
                                              const std::string& value, bool editable, bool mixed, size_t most,
                                              bool split = false);
std::vector<std::string> settings_title_split(Fonts& f, const Role& role, const std::string& title, int comma64 = 0);
std::vector<std::string> settings_title_lines(Fonts& f, const Role& role, const std::string& title,
                                              const std::vector<std::string>& values, bool editable = true,
                                              bool mixed = false);
bool settings_under(const std::vector<std::string>& lines);
int settings_title_form(const std::vector<std::string>& lines);
const std::string& settings_wide_line(Fonts& f, const Role& role, const std::vector<std::string>& lines);
struct SettingsParts {
    Rect band, title, value, sub, swatch, glow_clip;
    std::vector<GlowText> glow;
};
using LineBox = std::function<Rect(const GlowText&)>;
struct SettingsLines {
    std::vector<std::string> title, value;
};
int settings_value_text(Fonts& f, const Role& role, const std::string& title, const std::string& value, int top,
                        std::vector<GlowText>& t, bool split = true, int h = -1, bool edit = false,
                        bool editable = true, int title_lines = 1, bool mixed = false,
                        size_t most = (size_t)(tok::textLines >> kFxBits),
                        const std::vector<std::string>* shown = nullptr, bool cut = false);
int settings_rows_h(Fonts& f, size_t lines);
void settings_tops(const std::vector<int>& heights, std::vector<fx>& tops);
int settings_row_h(Fonts& f, const Role& role, const std::string& title, const std::string& value,
                   const std::vector<std::string>& words = {}, bool mixed = false,
                   size_t most = (size_t)(tok::textLines >> kFxBits), SettingsLines* laid = nullptr);
Rect settings_title_at(Fonts& f, const Role& role, size_t lines, int top, int clip_x, int h, int& base, int& pitch);
void settings_glow_text(Fonts& f, const Role& role, const std::vector<std::string>& lines, int top, int clip_x, int h,
                        int x64, std::vector<GlowText>& t, Rect& clip);
Rect settings_text_box(Fonts& f, const std::vector<GlowText>& t, Rect clip, const LineBox& box = {});
Rect settings_value_box(Fonts& f, const std::vector<GlowText>& t, Rect band, const LineBox& box = {});
SettingsParts settings_row_parts(Fonts& f, const Role& role, const std::string& title, const std::string& value,
                                 int top, int bottom,
                                 const std::vector<std::string>& words = {}, bool edit = false, bool mixed = false,
                                 const LineBox& box = {}, int h = -1, size_t most = (size_t)(tok::textLines >> kFxBits),
                                 const SettingsLines* laid = nullptr);
bool draw_settings_value(Canvas& c, Fonts& f, const Role& role, const std::string& title, const std::string& value,
                         int top, uint32_t rgb, int a256, int& clip_x, bool split = true, int h = -1,
                         bool edit = false, bool editable = true, int title_lines = 1, bool mixed = false,
                         size_t most = (size_t)(tok::textLines >> kFxBits),
                         const std::vector<std::string>* shown = nullptr, bool cut = false);
bool draw_settings_title(Canvas& c, Fonts& f, const Role& role, const std::vector<std::string>& lines, int top, int a256,
                         int clip_x, int h = -1, PressGlow* glow = nullptr, int64_t now = 0);
bool draw_settings_row(Canvas& c, Fonts& f, const Role& role, const std::string& title, const std::string& value, int top,
                       fx focus, const std::vector<std::string>& words = {}, bool lit = false, PressGlow* glow = nullptr,
                       int64_t now = 0, bool edit = false, bool mixed = false, int h = -1,
                       size_t most = (size_t)(tok::textLines >> kFxBits), const SettingsLines* laid = nullptr);
int settings_drawn_h(Fonts& f, const Role& role, size_t title_lines, size_t value_lines);
int settings_sub_lay(Fonts& f, const Role& role, const char* sub, int drawn, int block, size_t most,
                     std::vector<std::string>& lines, int& pad, int& sub_y);
Rect settings_sub_box(Fonts& f, const std::vector<std::string>& lines, int top, int sub_y, Rect clip,
                      const LineBox& box = {});
bool draw_settings_sub(Canvas& c, Fonts& f, const std::vector<std::string>& lines, int top, int sub_y, Rect clip,
                       int a256);
Zoom tile_zoom(Rect t, fx press);
void draw_art_tile(Canvas& c, const Image* img, Rect t, int border, const Zoom& z);
bool draw_art_tile(Canvas& c, Fonts& f, const Image* img, bool box, const std::string& name, Rect t, int border,
                   const Role& role = role::boxCaptionLib, int lines = tok::boxLines >> kFxBits);
GlyphRun reserved_run();
void grow_runs(std::vector<GlyphRun>& runs, size_t n);
bool lift_lines(Fonts& f, const GlyphRun* runs, size_t n, int* base, int x64, Rect clip, bool rtl = false);
bool lift_lines(Fonts& f, const std::vector<GlyphRun>& runs, std::vector<int>& base, int x64, Rect clip,
                bool rtl = false);
int mark_drop(Fonts& f, const TextStyle& ts, const std::string& s, int x64, Rect clip, int base, int above,
              int* top = nullptr);
bool draw_box_tile(Canvas& c, Fonts& f, const Role& role, const std::string& name, Rect t, int lines);
struct GlowRec {
    Rect r;
    int src = 0, hole = 0;
    fx level = 0;
    Rect clip{};
};
GlowRec tile_glow(const Image* img, bool box, Rect t, fx level);
int tile_glow_reach();
enum class GlowWarm { Have, Built, More };
GlowWarm tile_glow_warm(const GlowRec& g, int64_t until);
uint32_t tile_glow_builds();
bool tile_glow_have(const GlowRec& g);
void tile_glow_drop_pending();
void paint_press_glow(Canvas& c, const GlowRec& g, const std::vector<Rect>& holes, int a);
void paint_press_glow_cover(uint8_t* dst, int stride, Rect clip, const GlowRec& g, const std::vector<Rect>& holes);
void draw_press_glow(Canvas& c, const GlowRec& g, const std::vector<Rect>& holes = {});
void draw_press_glows(Canvas& c, const std::vector<GlowRec>& recs, const std::vector<Rect>& holes);
constexpr int ring_halo(int d)
{
    return std::max(1, (int)(((int64_t)tok::vol_glowRing * d + tok::vol_ring / 2) / tok::vol_ring));
}
void draw_ring_press(Canvas& c, GlyphCache& g, int d, int stroke, int cx, int cy, fx lit, int a256 = 256);
void draw_ring_press(Canvas& c, GlyphCache& g, int d, int stroke, int cx, int cy, fx lit, int a256, int halo,
                     int spread, fx halo_a);
void draw_ring_halo(Canvas& c, GlyphCache& g, int d, int stroke, int cx, int cy, int a, int halo, int spread);
void draw_ring_disc(Canvas& c, GlyphCache& g, int d, int stroke, int cx, int cy, int a);
void draw_ring_part_arc(Canvas& c, const Coverage& part, const Coverage& arc, int cx, int cy, uint32_t ink, int a);
void draw_glyph_press(Canvas& c, GlyphCache& g, const char* name, int size, int cx, int cy, fx lit, int a256 = 256);
void draw_letter_tile(Canvas& c, Rect t, int border, int border_a, uint32_t ground, const Zoom& z);

enum class PlayState { None, Playing, Paused, SeekForward, SeekBack };
enum class PowerSign : uint8_t { None, Charging, Plugged };
struct BatteryLook {
    int level = -2;
    PowerSign power = PowerSign::None;
    bool operator==(const BatteryLook& o) const { return level == o.level && power == o.power; }
    bool operator!=(const BatteryLook& o) const { return !(*this == o); }
    uint32_t key() const { return (uint32_t)level ^ (uint32_t)power << 16; }
};
struct StatusLook {
    BatteryLook battery;
    int wifi = -2, volume = -2, accent = -2;
    bool bt = false, link = false, percent = false, accent_off = false;
    std::string clock;
    PlayState play = PlayState::None;
    bool operator==(const StatusLook& o) const
    {
        return battery == o.battery && wifi == o.wifi && volume == o.volume && accent == o.accent && bt == o.bt &&
               link == o.link && percent == o.percent && accent_off == o.accent_off && clock == o.clock && play == o.play;
    }
};
struct StatusBox {
    fx top, height, right, gap, left, battery_w, battery_h, text, battery_nub = 0, battery_nub_h = 0;
};
inline constexpr StatusBox kNpStatus{tok::npStatusTop, tok::npStatusHeight, tok::npStatusRight, tok::npStatusGap,
                                     tok::npBackRingX + tok::npBackRing, tok::npStatusBatteryW, tok::npStatusBatteryH,
                                     tok::npStatusText, tok::npStatusBatteryNub, tok::npStatusBatteryNubH};
bool draw_status(Canvas& c, Fonts& f, GlyphCache& g, const BatteryLook& battery, PlayState st, int a256, bool bluetooth,
                 const std::string& clock, bool percent, int wifi, int volume, const StatusBox& box, bool phone,
                 uint32_t ink, int* x0 = nullptr);
void status_icons(std::vector<Icon>& out, const StatusBox& box);
int draw_power(Canvas& c, GlyphCache& g, PowerSign sign, int size, int right, int cy, int a256, uint32_t ink);
void draw_wifi(Canvas& c, GlyphCache& g, int size, int cx, int cy, int level, int a256, uint32_t ink = kWhite);
void wifi_icons(std::vector<Icon>& out, int size);
void draw_mic(Canvas& c, GlyphCache& g, int size, int cx, int cy, int a256, fx scale = kOne);
void mic_icons(std::vector<Icon>& out, int size);

}
