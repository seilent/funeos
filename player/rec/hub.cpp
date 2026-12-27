#include "hub.h"

#include <algorithm>

#include "../core/curves.h"
#include "../core/prof.h"
#include "../gfx/compose.h"
#include "../ui/accent.h"
#include "../ui/busydots.h"
#include "../ui/roles.h"
#include "../ui/size.h"

namespace fd::rec {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int ms(fx t) { return t >> kFxBits; }
fx progress_of(int64_t e, int dur) { return (fx)std::clamp<int64_t>(dur > 0 ? e * kOne / dur : kOne, 0, kOne); }
fx of64(int x64) { return (fx)((int64_t)x64 * 1024); }

constexpr Pivot kPivots[] = {Pivot::Boot, Pivot::Install, Pivot::Android, Pivot::Tools};

struct Layout {
    Rect screen = kScreen;
    fx edge = tok::hubEdge, right = canvas_w() - tok::hubEdge, pitch = sz().settingsPitch;
    fx hub_top = tok::page_contentTop, boot_top = tok::page_contentTop + tok::btRowDrop, sub_top = tok::contentTop;
    fx head_band = tok::headerBand, head_y = tok::headerXHeightBottom, line_y = tok::queueCountBaseline;
    fx slot_y = tok::page_contentTop + tok::btNameDrop, count_y = tok::contentTop + tok::npTimeDrop;
    fx bottom = content_bottom();
    int dialog_x = board::kColumnW / 2;
    Rect content{0, px(tok::page_contentTop), kPortraitW, kPortraitH};
    Rect sub{0, px(tok::contentTop), kPortraitW, kPortraitH};
    Rect head{0, 0, kPortraitW, px(tok::headerBand)};
    Rect strip{0, px(tok::pivotTop), kPortraitW, px(tok::pivotBottom)};
    Rect text{0, 0, px(canvas_w() - tok::hubEdge), kPortraitH};
    Rect bar{px(tok::hubEdge), px(tok::contentTop), px(canvas_w() - tok::hubEdge),
             px(tok::contentTop + tok::npProgressThick)};
    fx row(fx top, int k) const { return top + fx_mul(pitch, fx_int(k)); }
};

Layout lay() { return {}; }

TextStyle sub_head_style()
{
    TextStyle st = role::hubHeader.style();
    st.tcase = role::settingsItem.style().tcase;
    return st;
}

int title_base(Fonts& f, int top)
{
    TextStyle ts = sz().settingsItem.style();
    int asc = f.ascent(ts.px), desc = f.descent(ts.px);
    return top + (px(lay().pitch) - asc - desc) / 2 + asc;
}

}

void HubPage::park(const std::string& line)
{
    form_ = Form::Park;
    line_ = line;
    title_ = "recovery";
    over_ = ask_next_ = false;
    pmove_.stop();
    land();
    cancel_touch();
    dirty_ = true;
}

void HubPage::working(const std::string& line)
{
    park(line);
    form_ = Form::Working;
    toast_.hide();
}

void HubPage::hub(const std::string& line, const std::vector<Item>& items, int focus)
{
    gen_++;
    bool same = form_ == Form::Hub && items.size() == items_.size() &&
                std::equal(items.begin(), items.end(), items_.begin(),
                           [](const Item& a, const Item& b) { return a.row == b.row; });
    int to = std::clamp(focus, 0, std::max(0, (int)items.size() - 1));
    line_ = line;
    items_ = items;
    dirty_ = true;
    if (same && to == focus_) {
        measure();
        return;
    }
    focus_ = to;
    prev_focus_ = -1;
    mix_.set(kOne);
    if (form_ == Form::Page) {
        measure();
        return;
    }
    form_ = Form::Hub;
    title_ = "recovery";
    over_ = ask_next_ = false;
    pmove_.stop();
    motion_.end();
    chrome_.land();
    cancel_touch();
    active_ = items_.empty() ? Pivot::Boot : items_[(size_t)focus_].pivot;
    measure();
    warm_dialog(focus_);
}

void HubPage::progress(const Progress& p)
{
    bool same = form_ == Form::Progress && p.header == prog_.header && p.step == prog_.step &&
                (p.total == 0) == (prog_.total == 0);
    if (form_ != Form::Progress || (p.total == 0) != (prog_.total == 0))
        dots_at_ = -1;
    prog_ = p;
    if (same)
        return;
    form_ = Form::Progress;
    title_ = p.header;
    line_ = p.step;
    over_ = ask_next_ = false;
    pmove_.stop();
    land();
    cancel_touch();
    band_ok_ = false;
    dirty_ = true;
}

void HubPage::toast(const std::string& line, const std::string& sub, int64_t now)
{
    close(now);
    toast_.show(now, line, sub);
    toast_.set_place(Toast::Bottom, now);
    dirty_ = true;
}

void HubPage::dark(int64_t now)
{
    dark_ = black_ = true;
    off_at_ = now;
    cancel_touch();
}

void HubPage::light(int64_t now)
{
    if (dots_at_ >= 0 && off_at_ >= 0)
        dots_at_ += now - off_at_;
    off_at_ = -1;
    dark_ = black_ = false;
    dirty_ = true;
}

std::vector<Pivot> HubPage::pivots() const
{
    std::vector<Pivot> out;
    for (Pivot p : kPivots)
        if (p == Pivot::Boot || std::any_of(items_.begin(), items_.end(), [p](const Item& i) { return i.pivot == p; }))
            out.push_back(p);
    return out;
}

void HubPage::measure()
{
    std::vector<Pivot> now_shown = pivots();
    if (now_shown != shown_ || names_.empty()) {
        shown_ = now_shown;
        names_.clear();
        for (Pivot p : shown_)
            names_.push_back(pivot_name(p));
        chrome_.measure(fonts_, "recovery", names_);
    }
    auto it = std::find(shown_.begin(), shown_.end(), active_);
    chrome_.set_active(it == shown_.end() ? 0 : (int)(it - shown_.begin()));
}

Pivot HubPage::pivot() const { return active_; }

bool HubPage::shown(Pivot p) const { return std::find(shown_.begin(), shown_.end(), p) != shown_.end(); }

std::vector<int> HubPage::shown_items(Pivot p) const
{
    std::vector<int> out;
    for (size_t i = 0; i < items_.size(); i++)
        if (items_[i].pivot == p)
            out.push_back((int)i);
    return out;
}

int HubPage::index_in(int item) const
{
    std::vector<int> l = shown_items(active_);
    auto it = std::find(l.begin(), l.end(), item);
    return it == l.end() ? -1 : (int)(it - l.begin());
}

fx HubPage::rows_top(Pivot p) const { return p == Pivot::Boot ? lay().boot_top : lay().hub_top; }

void HubPage::bands(Pivot p, std::vector<Rect>& rows) const
{
    rows.clear();
    fx band = rows_top(p) - lay().hub_top;
    if (band)
        rows.push_back(PivotMotion::row_rect(lay().screen, lay().hub_top, band));
    int view = px64((pos64)rows_top(p) - off(p));
    std::vector<int> l = shown_items(p);
    for (size_t k = 0; k < l.size(); k++)
        rows.push_back(PivotMotion::row_rect(lay().screen, view, lay().row(0, (int)k), lay().pitch));
}

int HubPage::row_hit(fx x, fx y) const
{
    fx top = rows_top(active_);
    if (form_ != Form::Hub || x >= lay().right || y < top || y >= lay().bottom)
        return -1;
    std::vector<int> l = shown_items(active_);
    pos64 at = (pos64)y - top + (active_ == scroll_pivot_ ? scroll_.pos() : 0);
    int k = (int)(at / lay().pitch);
    return at >= 0 && k < (int)l.size() ? l[(size_t)k] : -1;
}

int HubPage::sub_hit(fx x, fx y) const
{
    if (form_ != Form::Page || x >= lay().right || y < lay().sub_top || y >= lay().bottom)
        return -1;
    pos64 at = (pos64)y - lay().sub_top + sub_scroll_.pos();
    int k = (int)(at / lay().pitch);
    return at >= 0 && k < (int)sub_.rows.size() ? k : -1;
}

bool HubPage::head_hit(fx x, fx y) const
{
    (void)x;
    return form_ == Form::Page && y >= 0 && y < lay().head_band;
}

bool HubPage::hits(fx x, fx y) const
{
    if (dark_)
        return false;
    if (form_ == Form::Page)
        return over_ ? menu_.hit(y) >= 0 : sub_hit(x, y) >= 0 || head_hit(x, y);
    if (form_ != Form::Hub)
        return false;
    return over_ ? menu_.hit(y) >= 0 : row_hit(x, y) >= 0 || chrome_.pivot_hit(x, y) >= 0;
}

void HubPage::open_ask(int item, int at, int64_t now)
{
    ink_ = Rect{};
    over_ = true;
    closing_ = false;
    over_at_ = now;
    ask_ = Ask::Row;
    ask_item_ = item;
    ask_at_ = at;
    ask_next_ = false;
    const Item& it = items_[(size_t)item];
    int lead = at == 0 ? (int)it.lead.size() : 0;
    menu_items_.assign(it.lead.begin(), it.lead.begin() + lead);
    menu_items_.push_back(it.title);
    menu_items_.push_back("cancel");
    menu_.open(Menu::Dialog, it.asks[(size_t)at], menu_items_, now, false, lead ? 0 : -1, false, lead);
    menu_.list().set_focus(lead + 1, 0, now, false);
    cancel_touch();
    dirty_ = true;
}

void HubPage::open_choices(int row, int64_t now)
{
    if (row < 0 || row >= (int)sub_.rows.size() || sub_.rows[(size_t)row].choices.empty())
        return;
    ink_ = Rect{};
    over_ = true;
    closing_ = false;
    over_at_ = now;
    ask_ = Ask::Choose;
    ask_item_ = row;
    ask_next_ = false;
    const Item& it = sub_.rows[(size_t)row];
    ask_key_ = it.key;
    ask_confirm_ = it.confirm;
    sure_ask_ = it.confirm_ask;
    menu_items_ = it.choices;
    menu_items_.push_back("cancel");
    menu_.open(Menu::Dialog, shown_name(it.title), menu_items_, now, false, -1, false, 0);
    menu_.list().set_focus(0, 0, now, false);
    cancel_touch();
    dirty_ = true;
}

int HubPage::dialog_pick(int it, int64_t now)
{
    int n = (int)menu_items_.size();
    if (ask_ == Ask::Row) {
        if (it == n - 2)
            return confirm_yes(now);
        if (it == n - 1)
            close(now);
        return -1;
    }
    if (it < 0 || it >= n)
        return -1;
    if (it == n - 1) {
        close(now);
        return -1;
    }
    if (ask_ == Ask::Choose && it == ask_confirm_) {
        sure_word_ = menu_items_[(size_t)it];
        close(now);
        ask_ = Ask::Sure;
        ask_next_ = true;
        return -1;
    }
    pick_key_ = ask_key_;
    pick_word_ = menu_items_[(size_t)it];
    picked_ = true;
    close(now);
    return -1;
}

int HubPage::confirm_yes(int64_t now)
{
    if (ask_item_ < 0 || ask_item_ >= (int)items_.size()) {
        close(now);
        return -1;
    }
    if (ask_at_ + 1 < (int)items_[(size_t)ask_item_].asks.size()) {
        close(now);
        ask_next_ = true;
        return -1;
    }
    close(now);
    return ask_item_;
}

void HubPage::settle(int64_t now)
{
    if (!over_ || !closing_ || moving(now))
        return;
    over_ = false;
    dirty_ = true;
    if (!ask_next_)
        return;
    if (ask_ == Ask::Row) {
        open_ask(ask_item_, ask_at_ + 1, now);
        return;
    }
    ink_ = Rect{};
    over_ = true;
    closing_ = false;
    over_at_ = now;
    ask_next_ = false;
    menu_items_ = {sure_word_, "cancel"};
    menu_.open(Menu::Dialog, sure_ask_, menu_items_, now, false, -1, false, 0);
    menu_.list().set_focus(1, 0, now, false);
    dirty_ = true;
}

void HubPage::close(int64_t now)
{
    ask_next_ = false;
    if (!over_ || closing_)
        return;
    closing_ = true;
    over_at_ = now;
    dirty_ = true;
}

bool HubPage::take_sub(std::string& key, std::string& word)
{
    if (!picked_)
        return false;
    picked_ = false;
    key = pick_key_;
    word = pick_word_;
    return true;
}

int HubPage::duration() const { return ms(closing_ ? tok::motion_dialogHide : tok::motion_dialog); }

bool HubPage::moving(int64_t now) const { return over_ && now - over_at_ < duration(); }

int HubPage::activate(int item, int64_t now)
{
    if (item < 0 || item >= (int)items_.size())
        return -1;
    if (!items_[(size_t)item].asks.empty()) {
        open_ask(item, 0, now);
        return -1;
    }
    return item;
}

void HubPage::move_focus(int to, int64_t now)
{
    if (to < 0 || to >= (int)items_.size())
        return;
    moved_ = true;
    if (to == focus_)
        return;
    prev_focus_ = focus_;
    focus_ = to;
    warm_dialog(to);
    mix_.run(now, 0, kOne, ms(tok::motion_focusAlpha), Curve::Linear);
    if (active_ == scroll_pivot_)
        keep_in_view(scroll_, index_in(to), lay().bottom - rows_top(active_), now);
    dirty_ = true;
}

void HubPage::keep_in_view(Scroll& sc, int k, fx view, int64_t now)
{
    if (k < 0)
        return;
    pos64 top = lay().row(0, k), h = lay().pitch, off = sc.target(), want = off;
    if (top < off)
        want = top;
    else if (top + h > off + view)
        want = top + h - view;
    want = std::clamp<pos64>(want, 0, sc.limit());
    if (want != off)
        sc.animate(now, want, ms(tok::motion_scroll), Curve::EaseIn);
}

void HubPage::scroll_to_focus()
{
    scroll_.stop();
    scroll_pivot_ = active_;
    limits();
    pos64 want = lay().row(0, std::max(0, index_in(focus_)) + 1) - (lay().bottom - rows_top(active_));
    scroll_.set(std::clamp<pos64>(want, 0, scroll_.limit()));
    dirty_ = true;
}

void HubPage::limits()
{
    auto over = [](size_t n, fx view) {
        pos64 o = (pos64)lay().row(0, (int)n) - view;
        return px((fx)o) <= 1 ? 0 : o;
    };
    scroll_.set_limit(over(shown_items(scroll_pivot_).size(), lay().bottom - rows_top(scroll_pivot_)));
    sub_scroll_.set_limit(over(sub_.rows.size(), lay().bottom - lay().sub_top));
}

void HubPage::focus_in_view(int64_t now)
{
    bool page = form_ == Form::Page;
    Scroll& sc = page ? sub_scroll_ : scroll_;
    fx view = lay().bottom - (page ? lay().sub_top : rows_top(active_));
    int n = page ? (int)sub_.rows.size() : (int)shown_items(active_).size();
    int k = page ? (sub_.head ? -1 : sub_.focus) : index_in(focus_);
    if (n == 0 || k < 0 || (!page && active_ != scroll_pivot_))
        return;
    pos64 top = sc.aim();
    int first = (int)((top + lay().pitch - 1) / lay().pitch), last = (int)((top + view) / lay().pitch) - 1;
    int to = std::clamp(k, std::min(first, n - 1), std::clamp(last, 0, n - 1));
    if (to == k)
        return;
    if (page)
        sub_focus_to(to, false, now);
    else
        move_focus(shown_items(active_)[(size_t)to], now);
}

void HubPage::sub_focus_to(int to, bool head, int64_t now)
{
    if (!head && (to < 0 || to >= (int)sub_.rows.size()))
        return;
    if (head == sub_.head && (head || to == sub_.focus))
        return;
    sub_.prev = sub_.head ? -1 : sub_.focus;
    sub_.head = head;
    if (!head) {
        sub_.focus = to;
        keep_in_view(sub_scroll_, to, lay().bottom - lay().sub_top, now);
        warm_dialog(to);
    }
    sub_mix_.run(now, 0, kOne, ms(tok::motion_focusAlpha), Curve::Linear);
    dirty_ = true;
}

void HubPage::land()
{
    motion_.end();
    chrome_.land();
    dirty_ = true;
}

void HubPage::warm_dialog(int item)
{
    TextStyle ts = role::dialogTitle.std_style(), is = sz().dialogItem.style(), ms = is;
    ms.tcase = Case::Mixed;
    std::vector<std::string> words = {"cancel"};
    std::string title;
    if (form_ == Form::Page) {
        if (item < 0 || item >= (int)sub_.rows.size())
            return;
        const Item& it = sub_.rows[(size_t)item];
        title = shown_name(it.title);
        words.insert(words.end(), it.choices.begin(), it.choices.end());
    } else {
        if (item < 0 || item >= (int)items_.size() || items_[(size_t)item].asks.empty())
            return;
        const Item& it = items_[(size_t)item];
        title = it.asks[0];
        words.push_back(it.title);
        for (const std::string& l : it.lead)
            fonts_.warm(ms, l.c_str(), Need::Predicted);
    }
    fonts_.warm(ts, title.c_str(), Need::Predicted);
    for (const std::string& w : words)
        fonts_.warm(is, w.c_str(), Need::Predicted);
}

bool HubPage::band_rows(int64_t now, int64_t was, std::vector<int>& rows) const
{
    rows.clear();
    bool page = form_ == Form::Page;
    if ((!page && form_ != Form::Hub) || pmove_.live() || motion_.active(now) || chrome_.moving(now) ||
        scroll_.moving() || sub_scroll_.moving() || drag_ || (!over_ && (!glow_ok_ || toast_.visible(now))))
        return false;
    const Tween& m = page ? sub_mix_ : mix_;
    bool fade = !m.done(now) || (was >= 0 && !m.done(was));
    bool glow = glow_.moving(now) || (was >= 0 && glow_.moving(was));
    if (fade && page && (sub_.head || sub_.prev < 0))
        return false;
    int focus = page ? sub_.focus : focus_, prev = page ? sub_.prev : prev_focus_;
    for (int i : {fade ? focus : -1, fade ? prev : -1, glow ? glow_.key() : -1}) {
        if (i < 0 || std::find(rows.begin(), rows.end(), i) != rows.end())
            continue;
        if ((page ? i >= (int)sub_.rows.size() : index_in(i) < 0) || row_rect(i).empty())
            return false;
        rows.push_back(i);
    }
    return !rows.empty();
}

bool HubPage::ends(int64_t now) const
{
    const Tween& m = form_ == Form::Page ? sub_mix_ : mix_;
    return frame_at_ >= 0 && ((!m.done(frame_at_) && m.done(now)) || (glow_.moving(frame_at_) && !glow_.moving(now)) ||
                              (motion_.active(frame_at_) && !motion_.active(now)) ||
                              (chrome_.moving(frame_at_) && !chrome_.moving(now)) ||
                              (moving(frame_at_) && !moving(now)));
}

Rect HubPage::layer_ink()
{
    Surface l = layer_.surface();
    Rect k{};
    for (int y = 0; y < l.h; y++) {
        const Pix* r = l.row(y);
        for (int x = 0; x < l.w; x++)
            if (r[x]) {
                k = k.empty() ? Rect{x, y, x + 1, y + 1} : k.unite(Rect{x, y, x + 1, y + 1});
                int e = l.w - 1;
                while (e > x && !r[e])
                    e--;
                k = k.unite(Rect{e, y, e + 1, y + 1});
                break;
            }
    }
    return k.empty() ? k : k.grow(px(tok::pressGlowDilate + tok::pressGlow)).intersect(lay().screen);
}

void HubPage::scan_page(int y0, int y1)
{
    Surface pg = page_.surface();
    if ((int)ground_row_.size() != pg.h) {
        Buffer col(1, pg.h);
        Canvas cc(col.surface());
        Rect r{0, 0, 1, pg.h};
        cc.set_clip(r);
        page_ground(cc, r, Scheme::Dark);
        ground_row_.assign(col.pix.begin(), col.pix.end());
        ink_x0_.assign((size_t)pg.h, 0);
        ink_x1_.assign((size_t)pg.h, pg.w);
    }
    for (int y = std::max(0, y0); y < std::min(pg.h, y1); y++) {
        const Pix* r = pg.row(y);
        Pix g = ground_row_[(size_t)y];
        int a = 0, b = pg.w;
        while (a < b && r[a] == g)
            a++;
        while (b > a && r[b - 1] == g)
            b--;
        ink_x0_[(size_t)y] = a;
        ink_x1_[(size_t)y] = b;
    }
}

void HubPage::scrim_page(const Surface& dst, int a)
{
    Surface pg = page_.surface();
    if (a <= 0 || a >= 256 || (int)ground_row_.size() != pg.h) {
        scrim(pg, dst, tok::color_bg, a);
        return;
    }
    for (int y = 0; y < pg.h; y++) {
        Pix* d = dst.row(y);
        Pix g = blend_px(ground_row_[(size_t)y], tok::color_bg, a);
        int x0 = ink_x0_[(size_t)y], x1 = ink_x1_[(size_t)y];
        std::fill(d, d + x0, g);
        std::fill(d + x1, d + pg.w, g);
        if (x1 > x0)
            scrim(pg, dst, Rect{x0, y, x1, y + 1}, tok::color_bg, a);
    }
}

Rect HubPage::row_rect(int item) const
{
    bool page = form_ == Form::Page;
    fx top = page ? lay().sub_top : rows_top(active_);
    fx y = lay().row(0, page ? item : index_in(item));
    int view = px64((pos64)top - (page ? sub_scroll_.pos() : off(active_)));
    return Rect{0, px64(y) + view, lay().screen.x1, px64((pos64)y + lay().pitch) + view}.intersect(
        Rect{0, px(top), lay().screen.x1, px(lay().bottom)});
}

void HubPage::flash(int item, int64_t now)
{
    glow_.down(item, now);
    flash_until_ = now + ms(tok::motion_press);
    dirty_ = true;
}

void HubPage::cancel_touch()
{
    if (drag_) {
        scroll_.end_drag();
        sub_scroll_.end_drag();
    }
    if (motion_.dragging()) {
        motion_.end();
        dirty_ = true;
    }
    drag_ = false;
    flash_until_ = -1;
    down_ = head_down_ = false;
    down_item_ = -1;
    swipe_.reset();
    if (glow_.off())
        dirty_ = true;
}

bool HubPage::switch_pivot(Pivot p, int64_t now, int dir)
{
    if (form_ != Form::Hub || over_ || paging(now) || !shown(p))
        return false;
    if (p == active_)
        return true;
    fx carried = motion_.dragging() ? motion_.offset() : 0;
    bool ready = motion_.prepared(pane_stamp());
    land();
    if (!ready)
        leave(now);
    int from = (int)(std::find(shown_.begin(), shown_.end(), active_) - shown_.begin());
    int to = (int)(std::find(shown_.begin(), shown_.end(), p) - shown_.begin());
    if (dir == 0)
        dir = loop_dir(from, to, (int)shown_.size());
    active_ = p;
    std::vector<int> l = shown_items(p);
    if (!l.empty()) {
        moved_ = true;
        prev_focus_ = -1;
        focus_ = l.front();
        mix_.set(kOne);
    }
    scroll_to_focus();
    cancel_touch();
    chrome_.switch_to(to, now, dir);
    motion_.begin(now, dir, carried);
    dirty_ = true;
    return true;
}

void HubPage::leave(int64_t now)
{
    Canvas pc(page_.surface());
    pc.set_clip(lay().content);
    fonts_.begin_frame(-1);
    page_ground(pc, lay().content, Scheme::Dark);
    draw_content(pc, active_, now);
    bands(active_, out_rows_);
    motion_.prepare(pane_stamp());
}

uint64_t HubPage::pane_stamp() const
{
    return stamp_mix({gen_, (uint64_t)active_, (uint64_t)off(active_), (uint64_t)focus_});
}

int HubPage::pivot_drag(const Event& e, int64_t now)
{
    if (e.kind == Ev::TouchMove) {
        swipe_.move(e.x, e.y, e.ms);
        motion_.drag(e.x - swipe_.origin_x());
        return -1;
    }
    Swipe s = swipe_.up(e.x, e.y, e.ms, e.bare_lift);
    auto it = std::find(shown_.begin(), shown_.end(), active_);
    int sn = (int)shown_.size(), d = s == Swipe::Left ? 1 : -1;
    int at = it != shown_.end() ? (int)((it - shown_.begin() + d + sn) % sn) : -1;
    bool turn = (s == Swipe::Left || s == Swipe::Right) && at >= 0 && sn >= 2;
    if (!turn || !switch_pivot(shown_[(size_t)at], now, d)) {
        motion_.release(now);
        cancel_touch();
    }
    return -1;
}

void HubPage::step_focus(int dir, int64_t now)
{
    std::vector<int> l = shown_items(active_);
    int k = index_in(focus_);
    if (k >= 0 && k + dir >= 0 && k + dir < (int)l.size()) {
        move_focus(l[(size_t)(k + dir)], now);
        return;
    }
    auto it = std::find(shown_.begin(), shown_.end(), active_);
    int at = (int)(it - shown_.begin()) + dir;
    if (it == shown_.end() || at < 0 || at >= (int)shown_.size())
        return;
    Pivot p = shown_[(size_t)at];
    if (!switch_pivot(p, now, dir))
        return;
    std::vector<int> in = shown_items(p);
    if (dir < 0 && !in.empty()) {
        focus_ = in.back();
        scroll_to_focus();
    }
}

HubPage::Side HubPage::row_side(int item) const
{
    Side s;
    s.text = items_[(size_t)item].title;
    s.st = sz().settingsItem.style();
    s.look = tok::type_settingsItem_alpha;
    s.x = of64(to64(lay().edge));
    int k = std::max(0, index_in(item));
    int top = px64(lay().row(0, k)) + px64((pos64)rows_top(active_) - off(active_));
    s.y = fx_int(title_base(fonts_, top));
    return s;
}

HubPage::Side HubPage::head_side() const
{
    Side s;
    s.text = sub_.word;
    s.st = sub_head_style();
    s.look = sub_.head ? tok::alpha_full : role::hubHeader.alpha;
    s.x = of64(to64(lay().edge));
    s.y = fx_int(px(lay().head_y));
    return s;
}

void HubPage::start_move(MoveKind k, const Side& a, const Side& b, int64_t now)
{
    int hpx = push_ ? b.st.px : a.st.px;
    leave_side_ = a;
    arrive_side_ = b;
    for (Side* m : {&leave_side_, &arrive_side_}) {
        m->s = fx_div(fx_int(m->st.px), fx_int(hpx));
        if (m->st.px != hpx && m->st.px > 0) {
            if (m->st.lay_px <= 0) {
                m->st.lay_px = m->st.px;
                m->st.lay_track64 = m->st.track64;
            }
            m->st.track64 = m->st.track64 * hpx / m->st.px;
            m->st.px = hpx;
        }
    }
    MoveEnds e;
    e.morph = true;
    e.morph_kind = MorphKind::Row;
    e.morph_s0 = leave_side_.s;
    e.morph_s1 = arrive_side_.s;
    e.morph_x0 = leave_side_.x;
    e.morph_x1 = arrive_side_.x;
    e.morph_y0 = leave_side_.y;
    e.morph_y1 = arrive_side_.y;
    e.morph_header_out = !push_;
    e.morph_header_in = push_;
    e.zoom = !push_;
    e.pivots = !push_;
    e.pivot_x = to_px(tok::motion_pivotInX);
    e.pivot_y = to_px(tok::motion_pivotInY);
    e.rows = true;
    e.rows_dx = to_px(tok::motion_rowsDx);
    e.px_u = ppu();
    e.sw = fx_int(kPortraitW);
    e.lhead = push_;
    e.leave_rows = !push_;
    e.lhead_base = e.zoom_base = fx_int(std_px(tok::page_headerBaseline));
    MoveForms f = MoveForms::board();
    f.content = push_ ? f.page_rows : f.hub_rows;
    pmove_.start(k, now, e, f);
    pmove_.release(Part::Content, now);
    dirty_ = true;
}

void HubPage::open_page(const std::string& word, const std::vector<Item>& rows, int from, int64_t now)
{
    if (form_ != Form::Hub || over_ || paging(now) || from < 0 || from >= (int)items_.size())
        return;
    land();
    cancel_touch();
    Side a = row_side(from);
    fonts_.begin_frame(-1);
    gen_++;
    Canvas lc(page_.surface());
    lc.set_clip(lay().screen);
    page_ground(lc, lay().screen, Scheme::Dark);
    lc.set_clip(lay().content);
    draw_content(lc, active_, now, from);
    sub_ = Sub{word, rows, 0, -1, false, items_[(size_t)from].row};
    sub_scroll_.stop();
    sub_scroll_.set(0);
    sub_mix_.set(kOne);
    form_ = Form::Page;
    title_ = word;
    Canvas ac(layer_.surface());
    ac.set_clip(lay().screen);
    page_ground(ac, lay().screen, Scheme::Dark);
    ac.set_clip(lay().sub);
    draw_sub(ac, now);
    push_ = true;
    start_move(MoveKind::T3, a, head_side(), now);
    warm_dialog(0);
}

void HubPage::page_rows(const std::vector<Item>& rows)
{
    sub_.rows = rows;
    if (sub_.focus >= (int)rows.size())
        sub_.focus = std::max(0, (int)rows.size() - 1);
    dirty_ = true;
}

bool HubPage::back(int64_t now)
{
    if (form_ != Form::Page || over_ || paging(now))
        return false;
    cancel_touch();
    int from = -1;
    for (size_t i = 0; i < items_.size(); i++)
        if (items_[i].row == sub_.row)
            from = (int)i;
    Side a = head_side();
    fonts_.begin_frame(-1);
    gen_++;
    Canvas lc(page_.surface());
    lc.set_clip(lay().screen);
    page_ground(lc, lay().screen, Scheme::Dark);
    lc.set_clip(lay().sub);
    draw_sub(lc, now);
    form_ = Form::Hub;
    title_ = "recovery";
    sub_.head = false;
    if (from < 0) {
        active_ = items_.empty() ? Pivot::Boot : items_[(size_t)focus_].pivot;
        measure();
        dirty_ = true;
        return true;
    }
    focus_ = from;
    prev_focus_ = -1;
    mix_.set(kOne);
    active_ = items_[(size_t)from].pivot;
    measure();
    for (Buffer* b : {&layer_, &scratch_}) {
        Canvas c(b->surface());
        c.set_clip(lay().screen);
        page_ground(c, lay().screen, Scheme::Dark);
        c.set_clip(lay().content);
        draw_content(c, active_, now, b == &layer_ ? from : -1);
    }
    Side b = row_side(from);
    row_bottom_ = fx_round(b.y) + std::max(1, fonts_.descent(b.st.px));
    push_ = false;
    start_move(MoveKind::T4, a, b, now);
    return true;
}

void HubPage::sub_event(const Event& e, bool tap, int64_t now)
{
    bool up = e.kind == Ev::Prev || e.kind == Ev::VolUp || e.kind == Ev::KnobCcw;
    bool down = e.kind == Ev::Next || e.kind == Ev::VolDown || e.kind == Ev::KnobCw;
    bool select = e.kind == Ev::PowerTap || e.kind == Ev::KnobSelect;
    if (up) {
        if (!sub_.head)
            sub_focus_to(sub_.focus - 1, sub_.focus == 0, now);
        return;
    }
    if (down) {
        if (sub_.head)
            sub_focus_to(0, false, now);
        else
            sub_focus_to(sub_.focus + 1, false, now);
        return;
    }
    if (select) {
        if (sub_.head) {
            back(now);
        } else {
            open_choices(sub_.focus, now);
            if (!over_)
                flash(sub_.focus, now);
        }
        return;
    }
    if (!tap)
        return;
    if (head_down_ && head_hit(down_x_, down_y_)) {
        back(now);
        return;
    }
    open_choices(sub_hit(down_x_, down_y_), now);
}

int HubPage::event(const Event& e, int64_t now)
{
    if (dark_ || (form_ != Form::Hub && form_ != Form::Page) || moving(now) || paging(now)) {
        cancel_touch();
        return -1;
    }
    limits();
    if (motion_.dragging() && (e.kind == Ev::TouchMove || e.kind == Ev::TouchUp))
        return pivot_drag(e, now);
    if (form_ == Form::Hub && motion_.lands(e, now)) {
        if (motion_.dragging())
            cancel_touch();
        land();
    }
    if (motion_.active(now)) {
        cancel_touch();
        return -1;
    }
    if (over_ && closing_) {
        settle(now);
        if (over_)
            return -1;
    }
    bool page = form_ == Form::Page;
    bool up = e.kind == Ev::Prev || e.kind == Ev::VolUp || e.kind == Ev::KnobCcw;
    bool down = e.kind == Ev::Next || e.kind == Ev::VolDown || e.kind == Ev::KnobCw;
    bool select = e.kind == Ev::PowerTap || e.kind == Ev::KnobSelect;
    Scroll& sc = page ? sub_scroll_ : scroll_;
    if (e.kind == Ev::TouchDown) {
        cancel_touch();
        down_ = true;
        down_x_ = e.x;
        down_y_ = e.y;
        vel_.clear();
        vel_.add(e.ms, e.y);
        if (!over_) {
            bool caught = sc.grab(e.ms);
            Gesture::Edge edge = page && e.x < tok::gesture_edge ? Gesture::Edge::Left : Gesture::Edge::None;
            swipe_.arm(e.x, e.y, edge, false, !page, e.ms);
            head_down_ = page && head_hit(e.x, e.y);
            down_item_ = caught ? -1 : page ? sub_hit(e.x, e.y) : row_hit(e.x, e.y);
            if (down_item_ >= 0) {
                if (page)
                    sub_focus_to(down_item_, false, now);
                else
                    move_focus(down_item_, now);
                glow_.down(down_item_, now);
                warm_dialog(down_item_);
                dirty_ = true;
            }
            int pv = page ? -1 : chrome_.pivot_hit(e.x, e.y);
            if (pv >= 0 && shown_[(size_t)pv] != active_ && !motion_.prepared(pane_stamp()))
                leave(now);
        }
        return -1;
    }
    if (e.kind == Ev::TouchMove) {
        if (!down_)
            return -1;
        vel_.add(e.ms, e.y);
        if (drag_) {
            sc.drag(e.y, e.ms);
            focus_in_view(now);
            content_dirty_ = true;
            return -1;
        }
        if (!over_)
            swipe_.move(e.x, e.y, e.ms);
        if (!page && !over_ && swipe_.state() == Gesture::State::Horizontal) {
            swipe_.keep();
            if (glow_.off())
                dirty_ = true;
            down_item_ = -1;
            if (!motion_.prepared(pane_stamp()))
                leave(now);
            motion_.drag(e.x - swipe_.origin_x());
            return -1;
        }
        if (!touch_tap(down_x_, down_y_, e.x, e.y)) {
            if (glow_.off())
                dirty_ = true;
            if (!over_ && sc.limit() > 0 && (page || active_ == scroll_pivot_) &&
                axis_of((int64_t)e.x - down_x_, (int64_t)e.y - down_y_) == Axis::Vertical) {
                drag_ = true;
                head_down_ = false;
                down_item_ = -1;
                swipe_.reset();
                sc.begin(e.y, e.ms);
            }
        }
        return -1;
    }
    bool tap = e.kind == Ev::TouchUp && down_ && touch_tap(down_x_, down_y_, e.x, e.y);
    if (e.kind == Ev::TouchUp) {
        if (!down_)
            return -1;
        down_ = false;
        if (drag_) {
            drag_ = false;
            vel_.add(e.ms, e.y);
            sc.release(now, vel_);
            swipe_.reset();
            content_dirty_ = true;
            return -1;
        }
        if (glow_.off())
            dirty_ = true;
        Swipe s = over_ ? Swipe::None : swipe_.up(e.x, e.y, e.ms, e.bare_lift);
        Gesture::Edge edge = swipe_.edge();
        swipe_.reset();
        if (!tap) {
            if (page && edge == Gesture::Edge::Left && s == Swipe::Right) {
                back(now);
            } else if (!page && (s == Swipe::Left || s == Swipe::Right) && shown_.size() >= 2) {
                auto it = std::find(shown_.begin(), shown_.end(), active_);
                int sn = (int)shown_.size(), d = s == Swipe::Left ? 1 : -1;
                int at = it != shown_.end() ? (int)((it - shown_.begin() + d + sn) % sn) : -1;
                if (at >= 0)
                    switch_pivot(shown_[(size_t)at], now, d);
            }
            return -1;
        }
    }
    if (over_) {
        if (up || down) {
            if (menu_.step(up ? -1 : 1, now))
                dirty_ = true;
            return -1;
        }
        int it = -1;
        if (select) {
            if (menu_.reveal_focus()) {
                dirty_ = true;
                return -1;
            }
            it = menu_.focus();
        } else if (tap) {
            it = menu_.hit(down_y_);
            if (it >= 0 && menu_.bring(it, now))
                return -1;
            if (it < 0 && !menu_.title_hit(down_x_, down_y_) && !menu_.lead_hit(down_y_))
                close(now);
        }
        return it >= 0 ? dialog_pick(it, now) : -1;
    }
    if (page) {
        sub_event(e, tap, now);
        return -1;
    }
    if (up || down) {
        step_focus(up ? -1 : 1, now);
        return -1;
    }
    if (select) {
        int item = focus_, r = activate(item, now);
        if (!over_)
            flash(item, now);
        return r;
    }
    if (tap) {
        int pv = chrome_.pivot_hit(down_x_, down_y_);
        if (pv >= 0) {
            std::vector<int> top = shown_items(active_);
            if (shown_[(size_t)pv] == active_ && !top.empty())
                move_focus(top[0], now);
            else
                switch_pivot(shown_[(size_t)pv], now, 1);
            return -1;
        }
        return activate(row_hit(down_x_, down_y_), now);
    }
    return -1;
}

fx HubPage::row_y(int item) const
{
    int k = index_in(item);
    return k < 0 ? -1 : lay().row(rows_top(active_), k) - (fx)off(active_) + lay().pitch / 2;
}

fx HubPage::sub_y(int row) const
{
    if (row < 0 || row >= (int)sub_.rows.size())
        return -1;
    return lay().row(lay().sub_top, row) - (fx)sub_scroll_.pos() + lay().pitch / 2;
}

int HubPage::tap_row(int item, int64_t now)
{
    fx x = canvas_w() / 2, y = form_ == Form::Page ? sub_y(item) : row_y(item);
    if ((form_ != Form::Hub && form_ != Form::Page) || y < 0)
        return -1;
    event({Ev::TouchDown, now, x, y}, now);
    return event({Ev::TouchUp, now, x, y}, now);
}

int HubPage::answer(bool yes, int64_t now)
{
    if ((form_ != Form::Hub && form_ != Form::Page) || moving(now) || !confirm_open())
        return -1;
    if (!yes) {
        close(now);
        return -1;
    }
    if (ask_ == Ask::Row)
        return confirm_yes(now);
    return dialog_pick(ask_ == Ask::Sure ? 0 : menu_.focus(), now);
}

int HubPage::item(int n, int64_t now)
{
    if ((form_ != Form::Hub && form_ != Form::Page) || moving(now) || paging(now))
        return -1;
    if (over_) {
        int lead = ask_ == Ask::Row ? (int)menu_items_.size() - 2 : 0;
        if (closing_ || n < lead)
            return -1;
        return dialog_pick(n, now);
    }
    if (form_ == Form::Page)
        return n >= 0 && n < (int)sub_.rows.size() ? tap_row(n, now) : -1;
    std::vector<int> l = shown_items(active_);
    return n >= 0 && n < (int)l.size() ? tap_row(l[(size_t)n], now) : -1;
}

void HubPage::home(int64_t now)
{
    if (over_ && closing_)
        ask_next_ = false;
    bool open = (form_ == Form::Hub || form_ == Form::Page) && confirm_open();
    if (open && moving(now)) {
        over_ = closing_ = ask_next_ = false;
        dirty_ = true;
    } else if (open) {
        close(now);
    } else if (form_ == Form::Page && !over_) {
        back(now);
    }
}

void HubPage::draw_head(Canvas& c, const std::string& word, const TextStyle& st, int a256)
{
    Rect keep = c.clip();
    c.set_clip(lay().head.intersect(keep));
    fonts_.draw(c, st, word.c_str(), to64(lay().edge), px(lay().head_y), kWhite,
                a256);
    c.set_clip(keep);
}

void HubPage::draw_word(Canvas& c, const Side& sd, fx s, fx x, fx y, int a256, int bottom)
{
    if (a256 <= 0)
        return;
    TextStyle st = sd.st;
    int p = std::max(1, fx_round(fx_mul(fx_int(st.px), s)));
    if (st.lay_px <= 0) {
        st.lay_px = st.px;
        st.lay_track64 = st.track64;
    }
    st.track64 = st.track64 * p / std::max(1, st.px);
    st.px = p;
    Rect keep = c.clip();
    c.set_clip(Rect{0, 0, lay().screen.x1, std::clamp(bottom, 0, lay().screen.y1)}.intersect(keep));
    if (!fonts_.draw(c, st, sd.text.c_str(), x >> 10, fx_round(y), kWhite, a256))
        dirty_ = true;
    c.set_clip(keep);
}

void HubPage::draw_form(Canvas& c)
{
    draw_head(c, title_, role::hubHeader.style(), alpha256(role::hubHeader.alpha));
    c.set_clip(lay().text);
    if (!line_.empty())
        fonts_.draw(c, role::listCount.style(), line_.c_str(), to64(lay().edge), px(lay().line_y), kWhite,
                    alpha256(role::listCount.alpha));
}

void HubPage::draw_lines(Canvas& c)
{
    if (line_.empty())
        return;
    Rect keep = c.clip();
    c.set_clip(lay().text.intersect(keep));
    fonts_.draw(c, role::listCount.style(), line_.c_str(), to64(lay().edge), px(lay().slot_y), kWhite,
                alpha256(role::listCount.alpha));
    c.set_clip(keep);
}

void HubPage::draw_content(Canvas& c, Pivot p, int64_t now, int hide, int only)
{
    Rect keep = c.clip();
    if (p == Pivot::Boot && only < 0)
        draw_lines(c);
    fx m = mix_.at(now);
    std::vector<int> l = shown_items(p);
    c.set_clip(Rect{0, px(rows_top(p)), lay().screen.x1, px(lay().bottom)}.intersect(keep));
    int view = px64((pos64)rows_top(p) - off(p));
    for (size_t k = 0; k < l.size(); k++) {
        int i = l[k];
        if (only >= 0 && i != only)
            continue;
        fx f = i == focus_ ? m : i == prev_focus_ ? kOne - m : 0;
        int top = px64(lay().row(0, (int)k)) + view;
        PressGlow* g = glow_.key() == i ? &glow_ : nullptr;
        const Item& it = items_[(size_t)i];
        const std::string& title = i == hide ? std::string() : it.title;
        row_draws_++;
        if (!draw_settings_row(c, fonts_, sz().settingsItem, title, it.value, top, f, {}, g && lit(now), g, now, false,
                               false, -1, 2))
            dirty_ = true;
    }
    c.set_clip(keep);
}

void HubPage::draw_sub(Canvas& c, int64_t now, int only)
{
    Rect keep = c.clip();
    c.set_clip(Rect{0, px(lay().sub_top), lay().screen.x1, px(lay().bottom)}.intersect(keep));
    fx m = sub_mix_.at(now);
    int view = px64((pos64)lay().sub_top - sub_scroll_.pos());
    for (size_t k = 0; k < sub_.rows.size(); k++) {
        int i = (int)k;
        if (only >= 0 && i != only)
            continue;
        fx f = !sub_.head && i == sub_.focus ? m : i == sub_.prev ? kOne - m : 0;
        int top = px64(lay().row(0, i)) + view;
        PressGlow* g = glow_.key() == i ? &glow_ : nullptr;
        const Item& it = sub_.rows[k];
        row_draws_++;
        if (!draw_settings_row(c, fonts_, sz().settingsItem, shown_name(it.title), it.value, top, f, {},
                               g && lit(now), g, now, false, false, -1, 2))
            dirty_ = true;
    }
    c.set_clip(keep);
}

int HubPage::bar_fill() const
{
    if (prog_.total == 0)
        return -1;
    Rect bar = lay().bar;
    uint64_t w = (uint64_t)(bar.x1 - bar.x0);
    return (int)std::min(w * std::min(prog_.done, prog_.total) / prog_.total, w * 99 / 100);
}

Rect HubPage::count_box() const
{
    TextStyle ts = role::listCount.style();
    int base = px(lay().count_y);
    return {0, base - fonts_.ascent(ts.px), lay().screen.x1, base + fonts_.descent(ts.px) + 1};
}

int64_t HubPage::band_at(int64_t now) const
{
    if (form_ != Form::Progress || dark_)
        return -1;
    int fill = bar_fill();
    if (!band_ok_ && !toast_.visible(now))
        return now;
    int64_t t = -1;
    auto take = [&](int64_t x) {
        if (t < 0 || x < t)
            t = x;
    };
    if (prog_.count != band_text_)
        take(std::max(now, text_at_));
    if (fill < 0 && band_fill_ >= 0)
        take(now);
    else if (fill >= 0 && fill != band_fill_)
        take(band_fill_ < 0 ? now : std::max(now, band_next_));
    return t;
}

void HubPage::draw_band(Canvas& c, int64_t now, bool ground)
{
    Rect bar = lay().bar, box = count_box();
    if (ground)
        for (const Rect& r : {bar, box}) {
            c.set_clip(r);
            page_ground(c, r, Scheme::Dark);
        }
    c.set_clip(bar);
    int fill = bar_fill();
    if (fill >= 0) {
        c.blend(bar, kWhite, alpha256(tok::alpha_low));
        c.blend({bar.x0, bar.y0, bar.x0 + fill, bar.y1}, accent(Scheme::Dark), 256);
        band_next_ = now + ms(tok::motion_progress);
    } else {
        if (dots_at_ < 0)
            dots_at_ = now;
        Rect dots[kBusyDots];
        int n = busy_dot_rects(bar, now - dots_at_, dots);
        for (int i = 0; i < n; i++)
            c.fill(dots[i], accent(Scheme::Dark));
    }
    band_fill_ = fill;
    if (prog_.count != band_text_ && (!ground || now >= text_at_)) {
        band_text_ = prog_.count;
        text_at_ = now + ms(tok::motion_progress);
    }
    c.set_clip(lay().text.intersect(box));
    if (!band_text_.empty())
        fonts_.draw(c, role::listCount.style(), band_text_.c_str(), to64(lay().edge), px(lay().count_y), kWhite,
                    alpha256(role::listCount.alpha));
    c.set_clip(lay().screen);
}

void HubPage::draw_page(Canvas& c, int64_t now)
{
    Rect keep = c.clip();
    c.set_clip(lay().screen.intersect(keep));
    page_ground(c, lay().screen, Scheme::Dark);
    if (form_ == Form::Page) {
        fx m = sub_mix_.at(now), hm = sub_.head ? m : sub_.prev < 0 ? kOne - m : 0;
        draw_head(c, title_, sub_head_style(), alpha256(fx_lerp(role::hubHeader.alpha, tok::alpha_full, hm)));
        c.set_clip(lay().sub.intersect(keep));
        draw_sub(c, now);
        c.set_clip(keep);
        return;
    }
    if (form_ != Form::Hub) {
        draw_form(c);
        if (form_ == Form::Progress)
            draw_band(c, now, false);
        return;
    }
    if (!chrome_.draw(c, fonts_, now))
        dirty_ = true;
    Rect area = lay().content;
    c.set_clip(area.intersect(keep));
    if (!motion_.active(now)) {
        draw_content(c, active_, now);
        c.set_clip(keep);
        return;
    }
    Rect band = motion_.in_band(area, now, pane_stamp());
    if (!band.empty()) {
        Canvas sc(scratch_.surface());
        sc.set_clip(band);
        page_ground(sc, band, Scheme::Dark);
        bool was = dirty_;
        dirty_ = false;
        draw_content(sc, active_, now);
        motion_.band_done(band, area, !dirty_);
        dirty_ = was || dirty_;
        if (band.y0 == area.y0)
            bands(active_, in_rows_);
    }
    bool in = motion_.entering(now);
    const std::vector<Rect>& rows = in ? in_rows_ : out_rows_;
    if (!rows.empty())
        motion_.compose(c, area, rows.data(), (int)rows.size(), now);
    c.set_clip(keep);
}

void HubPage::draw_move(Canvas& c, const Surface& dst, int64_t now)
{
    const PageMove& v = pmove_;
    c.set_clip(lay().screen);
    page_ground(c, lay().screen, Scheme::Dark);
    Rect leave = push_ ? lay().content : lay().sub, arrive = push_ ? lay().sub : lay().content;
    fx xa = to_px(lay().edge), base = fx_int(std_px(tok::page_headerBaseline)), pen = of64(chrome_.header_x64());
    fx hext = fx_int(std_px(tok::pivotTop) - std_px(tok::page_headerBaseline));
    auto header_word = [&](Part p) {
        fx s = v.at(p, Prop::S, now), ox = v.at(p, Prop::PX, now), oy = v.at(p, Prop::PY, now);
        fx y = oy + fx_mul(base - oy, s) + v.at(p, Prop::Y, now);
        Side w;
        w.text = chrome_.word();
        w.st = chrome_.header_style();
        draw_word(c, w, s, ox + fx_mul(pen - ox, s) + v.at(p, Prop::X, now), y,
                  alpha256(fx_mul(chrome_.header_alpha(), v.at(p, Prop::A, now))), fx_round(y + fx_mul(hext, s)));
    };
    fx la = v.at(Part::Leave, Prop::A, now);
    if (la > 0) {
        fx ls = v.at(Part::Leave, Prop::S, now);
        fx lx = fx_int(fx_round(v.at(Part::Leave, Prop::X, now))) + fx_mul(kOne - ls, xa);
        fx ly = v.at(Part::Leave, Prop::Y, now) + fx_mul(kOne - ls, fx_int(leave.y0));
        blend_scaled_rect(page_.surface(), nullptr, leave, dst, lay().screen, ls, lx, ly, 0, alpha256(la));
    }
    if (push_) {
        chrome_.set_header_part({0, 0, v.at(Part::LeaveHeader, Prop::A, now), false});
        for (int i = 0; i < chrome_.pivots(); i++)
            chrome_.set_pivot_part(i, {0, 0, v.at(Part::LeavePivots, Prop::A, now), false});
        if (!chrome_.draw(c, fonts_, now))
            dirty_ = true;
        chrome_.clear_parts();
        header_word(Part::LeaveWord);
    } else {
        fx lh = v.at(Part::LeaveHeader, Prop::A, now);
        if (lh > 0)
            draw_head(c, sub_.word, sub_head_style(), alpha256(fx_mul(leave_side_.look, lh)));
    }
    int64_t word_end = v.t0() + v.word_end();
    fx ca = v.at(Part::Content, Prop::A, now);
    if (ca > 0 && push_) {
        fx cs = v.at(Part::Content, Prop::S, now);
        fx rx = fx_int(fx_round(v.at(Part::Content, Prop::X, now))) + fx_mul(kOne - cs, xa);
        fx ry = fx_mul(kOne - cs, fx_int(lay().screen.y1) - to_px(tok::motion_rowsYa));
        blend_scaled_rect(layer_.surface(), nullptr, arrive, dst, arrive, cs, rx, ry, 0, alpha256(ca));
    } else if (ca > 0) {
        blend_shifted(now >= word_end ? scratch_.surface() : layer_.surface(), dst, arrive, 0, alpha256(ca));
    }
    if (push_) {
        fx ha = v.at(Part::Header, Prop::A, now);
        if (ha > 0)
            draw_head(c, sub_.word, sub_head_style(), alpha256(fx_mul(arrive_side_.look, ha)));
    } else {
        fx ha = v.at(Part::Header, Prop::A, now);
        fx pa = v.at(Part::Pivots, Prop::A, now), pxv = v.at(Part::Pivots, Prop::X, now);
        chrome_.set_header_part({0, 0, ha, ha <= 0});
        for (int i = 0; i < chrome_.pivots(); i++)
            chrome_.set_pivot_part(i, {pxv >> 10, fx_round(v.at(Part::Pivots, Prop::Y, now)), pa, pa <= 0});
        if (!chrome_.draw(c, fonts_, now))
            dirty_ = true;
        chrome_.clear_parts();
        if (ha <= 0)
            header_word(Part::Zoom);
    }
    if (now < word_end) {
        fx s = v.at(Part::Word, Prop::S, now), x = v.at(Part::Word, Prop::X, now), y = v.at(Part::Word, Prop::Y, now);
        fx s0 = 0, s1 = 0;
        bool spans = v.span(Part::Word, Prop::S, s0, s1) && s1 != s0;
        fx p = spans ? std::clamp(fx_div(s - s0, s1 - s0), (fx)0, kOne) : kOne;
        fx wext = fx_int(px(lay().head_band) - px(lay().head_y));
        int bottom = push_ ? fx_round(fx_lerp(fx_int(lay().screen.y1), y + fx_mul(wext, s), p)) : row_bottom_;
        const Side& w = push_ ? arrive_side_ : leave_side_;
        draw_word(c, w, s, x, y, alpha256(fx_mul(w.look, v.at(Part::Word, Prop::A, now))), bottom);
    }
    c.set_clip(lay().screen);
}

void HubPage::frame(int64_t now, Presenter& p)
{
    int64_t was = frame_at_;
    frame_at_ = now;
    auto show = [&p](Rect r) {
        prof::Scope ps(prof::Copy);
        p.present(r);
    };
    fonts_.begin_frame(-1);
    toast_.lay(fonts_);
    settle(now);
    if (flash_until_ >= 0 && now >= flash_until_) {
        flash_until_ = -1;
        if (!down_ && glow_.off())
            dirty_ = true;
    }
    limits();
    if (scroll_pivot_ != active_)
        scroll_to_focus();
    bool line = scroll_.following() || sub_scroll_.following();
    bool scrolled = scroll_.step(now);
    scrolled = sub_scroll_.step(now) || scrolled;
    if (line)
        focus_in_view(now);
    if (pmove_.live() && now >= pmove_.end_at()) {
        pmove_.stop();
        dirty_ = true;
    }
    Surface dst = p.draw_target();
    Canvas c(dst);
    if (dark_) {
        c.set_clip(lay().screen);
        c.fill(lay().screen, tok::color_black);
        show(lay().screen);
        black_ = dirty_ = false;
        return;
    }
    if (form_ == Form::Progress && band_ok_ && !dirty_ && !over_ && !pmove_.live() && !toast_.visible(now)) {
        Rect bar = lay().bar, box = count_box();
        draw_band(c, now, true);
        show(Rect{0, std::min(bar.y0, box.y0), lay().screen.x1, std::max(bar.y1, box.y1)});
        return;
    }
    bool redo = dirty_;
    dirty_ = false;
    if (!over_)
        page_ok_ = page_base_ = layer_ok_ = false;
    bool content = scrolled || content_dirty_ ||
                   (form_ == Form::Hub && (motion_.active(now) || (was >= 0 && motion_.active(was))));
    content_dirty_ = false;
    std::vector<int> band;
    bool banded = !redo && !content && band_rows(now, was, band);
    auto draw_bands = [&](Canvas& bc) {
        Rect all{};
        for (int i : band) {
            Rect r = row_rect(i);
            bc.set_clip(r);
            page_ground(bc, r, Scheme::Dark);
            if (form_ == Form::Page)
                draw_sub(bc, now, i);
            else
                draw_content(bc, active_, now, -1, i);
            all = all.empty() ? r : all.unite(r);
        }
        bc.set_clip(lay().screen);
        return all;
    };
    if (banded && !over_) {
        show(draw_bands(c));
        return;
    }
    bool strip = form_ == Form::Hub && (chrome_.moving(now) || (was >= 0 && chrome_.moving(was)));
    bool toast = toast_.moving(now);
    bool still = mix_.done(now) && sub_mix_.done(now) && !glow_.moving(now) && !ends(now);
    if (!redo && !over_ && !pmove_.live() && (form_ == Form::Hub || form_ == Form::Page) && still &&
        (content || strip || toast)) {
        Rect d{};
        for (Rect r : {content ? (form_ == Form::Page ? lay().sub : lay().content) : Rect{},
                       strip ? lay().strip : Rect{}, toast ? toast_.rect() : Rect{}, toast ? toast_drawn_ : Rect{}})
            if (!r.empty())
                d = d.empty() ? r : d.unite(r);
        c.set_clip(d);
        draw_page(c, now);
        c.set_clip(d);
        toast_.draw(c, fonts_, now);
        toast_drawn_ = toast_.visible(now) ? toast_.rect() : Rect{};
        c.set_clip(lay().screen);
        show(d);
        glow_ok_ = !toast_.visible(now);
        return;
    }
    if (pmove_.live()) {
        draw_move(c, dst, now);
    } else if (!over_) {
        draw_page(c, now);
    } else {
        bool live = !mix_.done(now) || !sub_mix_.done(now) || glow_.moving(now) || scroll_.moving() ||
                    sub_scroll_.moving();
        if (banded && page_base_) {
            gen_++;
            Canvas pc(page_.surface());
            draw_bands(pc);
            for (int i : band) {
                Rect r = row_rect(i);
                scan_page(r.y0, r.y1);
            }
            page_ok_ = !live && !dirty_;
        } else if (redo || live || scrolled || !page_ok_) {
            gen_++;
            Canvas pc(page_.surface());
            draw_page(pc, now);
            ground_row_.clear();
            scan_page(0, kPortraitH);
            page_ok_ = !live && !dirty_;
            page_base_ = !dirty_;
            under_draws_++;
        }
        if (menu_.advance(now) || redo || !layer_ok_ || menu_.animating(now) || menu_.thumb_fade().fading(now)) {
            Canvas lc(layer_.surface());
            Rect clear = ink_.empty() ? lay().screen : ink_;
            lc.set_clip(clear);
            lc.fill(clear, tok::color_black);
            lc.set_clip(lay().screen);
            bounds_ = menu_.render(lc, fonts_, now);
            if (ink_.empty())
                ink_ = menu_.scrolls() ? bounds_.intersect(lay().screen) : layer_ink();
            layer_ok_ = !menu_.animating(now) && !dirty_;
            under_draws_++;
        }
        fx t = progress_of(now - over_at_, duration());
        fx pop = curve(Curve::Pop, t);
        fx o = closing_ ? kOne - pop : pop;
        fx s = closing_ ? kOne : fx_lerp(tok::motion_dialogScale, kOne, curve(Curve::BezierPop, t));
        scrim_page(dst, alpha256(fx_mul(o, tok::motion_dialogScrim)));
        coverage_scaled(layer_.surface(), nullptr, dst, ink_, s, lay().dialog_x, lay().screen.y1 / 2, kWhite,
                        alpha256(o));
    }
    c.set_clip(lay().screen);
    toast_.draw(c, fonts_, now);
    toast_drawn_ = toast_.visible(now) ? toast_.rect() : Rect{};
    show(lay().screen);
    band_ok_ = form_ == Form::Progress && !toast_.visible(now);
    glow_ok_ = !toast_.visible(now);
}

bool HubPage::animating(int64_t now, bool dots) const
{
    if (dark_)
        return black_;
    return dirty_ || moving(now) || toast_.moving(now) ||
           (over_ && (closing_ || menu_.gliding() || menu_.animating(now) || menu_.thumb_fade().fading(now))) ||
           !mix_.done(now) || !sub_mix_.done(now) || ends(now) || motion_.active(now) || chrome_.moving(now) ||
           (frame_at_ >= 0 && (motion_.active(frame_at_) || chrome_.moving(frame_at_))) || glow_.moving(now) ||
           (flash_until_ >= 0 && now >= flash_until_) || scroll_.moving() || sub_scroll_.moving() || drag_ ||
           pmove_.live() || (band_at(now) >= 0 && band_at(now) <= now) ||
           (dots && form_ == Form::Progress && prog_.total == 0);
}

int64_t HubPage::wake_at(int64_t now) const
{
    int64_t t = toast_.wake_at(now), b = band_at(now), m = over_ ? menu_.thumb_fade().wake_at(now) : -1;
    for (int64_t x : {b, m, flash_until_})
        if (x >= 0 && (t < 0 || x < t))
            t = x;
    return t;
}

const char* HubPage::motion(int64_t now) const
{
    if (dark_)
        return nullptr;
    if (paging(now))
        return push_ ? "push" : "pop";
    if (motion_.active(now) || chrome_.moving(now))
        return "pivot";
    if (over_ && (moving(now) || closing_))
        return "dialog";
    if (toast_.moving(now))
        return "toast";
    if (scroll_.moving() || sub_scroll_.moving() || drag_)
        return "scroll";
    if (glow_.moving(now))
        return "glow";
    if (form_ == Form::Progress && prog_.total == 0)
        return "dots";
    return nullptr;
}

}
