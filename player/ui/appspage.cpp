#include "appspage.h"

#include <algorithm>
#include <cstdio>
#include <iterator>

#include "../board/board.h"
#include "../core/gesture.h"
#include "../gfx/wrap.h"
#include "../lib/arena.h"
#include "../lib/art.h"
#include "accent.h"
#include "rows.h"
#include "size.h"

namespace fd {

namespace {

uint64_t hash_id(const std::string& s)
{
    uint64_t h = 1469598103934665603ull;
    for (unsigned char ch : s)
        h = (h ^ ch) * 1099511628211ull;
    return h | 1;
}

}

void AppRows::fill(int row, Row& out) const
{
    const AppsRow& r = v[(size_t)row];
    out.kind = Row::Item;
    out.primary = r.name;
    out.secondary = r.word;
}

uint64_t AppRows::key(int row, int) const
{
    const AppsRow& r = v[(size_t)row];
    return hash_id(r.installed ? r.id : r.file);
}

bool AppRows::find(uint64_t k, int& row, int& col) const
{
    for (int r = 0; r < count(); r++)
        if (key(r, 0) == k) {
            row = r;
            col = 0;
            return true;
        }
    return false;
}

void AppsPage::start()
{
    chrome_.measure(fonts_, "apps", {});
    list_.attach(&rows_, kept_u(tok::detailRow), tok::page_contentTop, content_bottom());
    list_.press_rows = true;
    list_.art_rows = true;
}

void AppsPage::open(int64_t now)
{
    pick_ = -1;
    list_.reset_model(&rows_, now, 0);
    if (rows_.count())
        list_.set_focus(0, 0, now, false);
    list_.scroll().set(0);
    dirty_ = true;
}

void AppsPage::set_rows(const std::vector<AppsRow>& rows, int64_t now)
{
    if (rows == rows_.v)
        return;
    bool same = rows.size() == rows_.v.size();
    for (size_t i = 0; same && i < rows.size(); i++)
        same = rows[i].id == rows_.v[i].id && rows[i].file == rows_.v[i].file;
    uint64_t key = list_.model() && rows_.count() ? list_.focus_key() : 0;
    const AppsRow* was = focused();
    std::string was_id = was && !was->installed ? was->id : std::string();
    rows_.v = rows;
    int fr, fc;
    if (!was_id.empty() && !rows_.find(key, fr, fc))
        for (const AppsRow& r : rows_.v)
            if (r.installed && r.id == was_id)
                key = hash_id(r.id);
    if (!list_.model())
        return;
    if (!same) {
        pick_ = -1;
        list_.reset_model(&rows_, now, key);
    }
    list_.invalidate();
    dirty_ = true;
}

const AppsRow* AppsPage::focused() const
{
    int r = list_.focus_row();
    return r >= 0 && r < rows_.count() ? &rows_.v[(size_t)r] : nullptr;
}

const AppsRow* AppsPage::picked() const
{
    return pick_ >= 0 && pick_ < rows_.count() ? &rows_.v[(size_t)pick_] : nullptr;
}

bool AppsPage::has_icon(const std::string& id) const
{
    auto it = icons_.find(id);
    return it != icons_.end() && it->second.ok;
}

void AppsPage::set_library(std::shared_ptr<const Snapshot> s, int64_t now)
{
    (void)now;
    snap_ = std::move(s);
}

Rect AppsPage::content_rect() const { return {0, px(tok::page_contentTop), kPortraitW, px(content_bottom())}; }

void AppsPage::prepare()
{
    int lo = std::max(0, list_.first_visible() - kAheadRows);
    int hi = std::min(rows_.count() - 1, list_.last_visible() + kAheadRows);
    for (auto it = icons_.begin(); it != icons_.end();) {
        bool kept = false;
        for (int r = lo; r <= hi; r++)
            kept = kept || (rows_.v[(size_t)r].id == it->first && rows_.v[(size_t)r].icon == it->second.png);
        it = kept ? std::next(it) : icons_.erase(it);
    }
    for (int i = lo; i <= hi; i++) {
        const AppsRow& r = rows_.v[(size_t)i];
        if (!r.installed || !r.icon || r.icon->empty() || icons_.count(r.id))
            continue;
        Icon& ic = icons_[r.id];
        ic.png = r.icon;
        Arena arena;
        Thumbs th;
        th.want = 1u;
        std::string why;
        if (arena.init(kBtArtArena) &&
            decode_art_mem((const uint8_t*)r.icon->data(), r.icon->size(), arena, th, &why) == ArtStatus::Ok &&
            th.px[0] > 0 && !th.mem[0].empty()) {
            thumb_image(th.mem[0].data(), th.px[0], ic.img);
            ic.ok = true;
        } else {
            fprintf(stderr, "funeos: apps: %s icon not decoded: %s\n", r.id.c_str(), why.c_str());
        }
        dirty_ = true;
        return;
    }
}

void AppsPage::drop_icons() { icons_.clear(); }

const Image* AppsPage::icon(const AppsRow& r) const
{
    auto it = icons_.find(r.id);
    return it != icons_.end() && it->second.ok && it->second.png == r.icon ? &it->second.img : nullptr;
}

uint64_t AppsPage::row_art(int row)
{
    if (row < 0 || row >= (int)rows_.v.size())
        return 0;
    const AppsRow& r = rows_.v[(size_t)row];
    auto ic = icons_.find(r.id);
    bool missing = !r.icon || (ic != icons_.end() && ic->second.png == r.icon && !ic->second.ok);
    return stamp_mix({(uint64_t)(uintptr_t)r.icon.get(), (uint64_t)(icon(r) != nullptr), (uint64_t)missing});
}

bool AppsPage::row_text(const AppsRow& r, int top, TileText& t)
{
    t.ts = role::detailTitle.style();
    int tx = px(tok::detailTextX), right = px(canvas_w() - tok::hubEdge);
    int dot = fx_round(fx_mul(tok::capHeight, fx_int(t.ts.px)));
    t.x64 = (tx + dot) * 64 + fonts_.width64(t.ts, " ");
    t.lines = wrap_lines(fonts_, t.ts, r.name, right * 64 - t.x64, (size_t)(tok::detailTitleLines >> kFxBits));
    t.clip = Rect{tx, top, right, top + px(tok::detailRow)};
    t.hi = tok::alpha_full;
    t.lo = tok::alpha_high;
    t.ys.clear();
    std::vector<GlyphRun> rs;
    for (size_t i = 0; i < t.lines.size(); i++) {
        t.ys.push_back(top + px(tok::detailTitleDrop + (fx)i * tok::detailTitlePitch));
        rs.push_back(fonts_.run(t.ts, t.lines[i], Dir::Auto));
    }
    return lift_lines(fonts_, rs, t.ys, t.x64, t.clip);
}

bool AppsPage::tile_text(int row, int top, int64_t now, TileText& t)
{
    (void)now;
    if (row < 0 || row >= (int)rows_.v.size())
        return false;
    Scope scope(Fit::Std, "apps.rows");
    return row_text(rows_.v[(size_t)row], top, t);
}

bool AppsPage::cell_glow(int row, int col, bool focused, fx level, GlowRec& g)
{
    (void)focused;
    if (col || row < 0 || row >= (int)rows_.v.size() || row < list_.first_visible() || row > list_.last_visible())
        return false;
    Scope scope(Fit::Std, "apps.rows");
    const AppsRow& r = rows_.v[(size_t)row];
    int side = std_px(tok::tileL), x = px(tok::hubEdge), top = list_.row_px(row);
    auto ic = icons_.find(r.id);
    bool missing = !r.icon || (ic != icons_.end() && ic->second.png == r.icon && !ic->second.ok);
    g = tile_glow(icon(r), missing, Rect{x, top, x + side, top + side}, level);
    g.clip = content_rect();
    return true;
}

void AppsPage::glow_holes(std::vector<Rect>& out)
{
    out.clear();
    Scope scope(Fit::Std, "apps.rows");
    int side = std_px(tok::tileL), x = px(tok::hubEdge);
    for (int i = list_.first_visible(); i <= list_.last_visible() && i < (int)rows_.v.size(); i++) {
        const Image* img = icon(rows_.v[(size_t)i]);
        if (img && img->w == side)
            out.push_back(Rect{x, list_.row_px(i), x + side, list_.row_px(i) + side});
    }
}

void AppsPage::draw_row(Canvas& c, const AppsRow& r, int top, int row, int64_t now)
{
    Scope scope(Fit::Std, "apps.rows");
    int side = std_px(tok::tileL), x = px(tok::hubEdge);
    Rect art{x, top, x + side, top + side};
    const Image* img = icon(r);
    auto ic = icons_.find(r.id);
    bool missing = !r.icon || (ic != icons_.end() && ic->second.png == r.icon && !ic->second.ok);
    if (!draw_art_tile(c, fonts_, img, missing, r.name, art, 0, role::boxCaptionLib, tok::boxLines >> kFxBits))
        retry_ = true;
    if (img && img->w == side)
        glow_holes_.push_back(art);
    fx frame = list_.press_frame(row, 0, now);
    if (frame > 0) {
        GlowRec g = tile_glow(img, missing, art, frame);
        g.clip = c.clip();
        glows_.push_back(g);
    }
    TileText tt;
    if (!row_text(r, top, tt))
        retry_ = true;
    TextStyle ts = tt.ts;
    int tx = tt.clip.x0;
    int dot = fx_round(fx_mul(tok::capHeight, fx_int(role::detailTitle.style().px)));
    int cap = fx_round(fx_mul(tok::capHeight, fx_int(ts.px)));
    int stroke = std::max(1, dot * px(tok::ringStrokeFocused) / px(tok::rowPlayRing));
    int nx64 = tt.x64, right = tt.clip.x1;
    const std::vector<std::string>& lines = tt.lines;
    fx al = list_.row_alpha(row, now, tok::alpha_full, tok::alpha_high);
    Rect clip = tt.clip;
    fx pitch = tok::detailTitlePitch;
    fx subp = tok::detailSubPitch;
    const std::vector<int>& ys = tt.ys;
    int base = ys.empty() ? top + px(tok::detailTitleDrop) : ys[0];
    draw_centered(c, glyphs_.ring(dot, stroke), tx + dot / 2, base - (cap + 1) / 2, kWhite, alpha256(tok::alpha_full));
    PressGlow* glow = list_.glow(row, now);
    std::vector<GlowText> gt;
    for (size_t i = 0; glow && i < lines.size(); i++)
        gt.push_back({ts, lines[i], nx64, ys[i]});
    if (glow && !glow->draw(c, fonts_, gt, clip, {}, now))
        retry_ = true;
    for (size_t i = 0; i < lines.size(); i++)
        if (!draw_clipped(c, fonts_, ts, lines[i], nx64, ys[i], alpha256(al), clip, {}, kWhite))
            retry_ = true;
    if (r.word.empty())
        return;
    int n = std::max<int>(1, (int)lines.size());
    TextStyle ws = role::detailSub.style();
    std::vector<std::string> words =
        wrap_lines(fonts_, ws, r.word, (right - tx) * 64, (size_t)(tok::detailTitleLines >> kFxBits));
    for (size_t i = 0; i < words.size(); i++) {
        int sub = top + px(tok::detailTitleDrop + (n - 1) * pitch + (fx)(i + 1) * subp);
        if (!draw_clipped(c, fonts_, ws, words[i], tx * 64, sub, alpha256(role::detailSub.alpha),
                          {tx, top, right, top + px(tok::detailRow)}, {}, kWhite))
            retry_ = true;
    }
}

std::vector<std::string> AppsPage::empty_lines() const
{
    std::vector<std::string> out = {"no apps"};
    if (board::kHosted)
        return out;
    int w64 = px(canvas_w() - 2 * tok::hubEdge) * 64;
    for (const std::string& l : wrap_lines(fonts_, role::quickplayHint.style(), "put apps in the apps folder", w64, 2))
        out.push_back(l);
    return out;
}

void AppsPage::draw_content(Canvas& c, int64_t now, bool hide_focus, bool)
{
    (void)hide_focus;
    page_ground(c, content_rect(), ui_scheme());
    if (!rows_.count()) {
        std::vector<std::string> lines = empty_lines();
        for (size_t i = 0; i < lines.size(); i++)
            draw_line(c, (pos64)i * tok::qpHintPitch, lines[i], list_.view_px());
        return;
    }
    glows_.clear();
    glow_holes_.clear();
    for (int r = list_.first_visible(); r <= list_.last_visible(); r++) {
        int top = list_.row_px(r);
        draw_row(c, rows_.v[(size_t)r], top, r, now);
    }
    draw_press_glows(c, glows_, glow_holes_);
}

void AppsPage::render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered)
{
    retry_ = false;
    c.set_clip(kScreen);
    page_ground(c, kScreen, ui_scheme());
    if (!bare && !chrome_.draw(c, fonts_, now))
        retry_ = true;
    c.set_clip(content_rect());
    draw_content(c, now, hide_focus, covered);
    paint_thumb(c, now);
    drawn_off_ = list_.offset();
    c.set_clip(kScreen);
    drawn_at_ = now;
    dirty_ = retry_;
}

bool AppsPage::selection(std::vector<uint32_t>& tracks, uint32_t& start) const
{
    tracks.clear();
    start = 0;
    return false;
}

DetailPage::Act AppsPage::event(const Event& e, int64_t now)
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
