#include "svcpage.h"

#include <algorithm>
#include <iterator>

#include "../board/board.h"
#include "../core/gesture.h"
#include "../svc/proto.h"
#include "accent.h"
#include "hub.h"
#include "nowplaying.h"
#include "size.h"

namespace fd {

namespace {

static_assert(!landscape() || !board::kHasWifi,
              "service pages draw the portrait grid, a landscape board with them needs grid_lay()");

int to64(fx u) { return (to_px(u) + 512) >> 10; }

std::string ascii_lower(const std::string& s)
{
    std::string out = s;
    for (char& c : out)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return out;
}

uint64_t mix(uint64_t h, uint64_t v)
{
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h;
}

}

void SvcFeed::reset(const std::string& node, bool search, bool all, bool local)
{
    node_ = node;
    search_ = search;
    all_ = all;
    local_ = local;
    known_ = headed_ = mixed_ = false;
    total_ = 0;
    err_ = SvcPageErr::None;
    wins_.clear();
    asks_.clear();
    out_.clear();
    failed_.clear();
    old_.clear();
    seen_first_ = seen_last_ = UINT32_MAX;
}

void SvcFeed::reload()
{
    if (!known_) {
        reset(node_, search_, all_, local_);
        return;
    }
    old_.clear();
    for (const auto& w : wins_)
        old_.insert(w.first);
    asks_.clear();
    out_.clear();
    failed_.clear();
    seen_first_ = seen_last_ = UINT32_MAX;
}

void SvcFeed::want_all()
{
    all_ = true;
    asks_.clear();
    out_.clear();
    failed_.clear();
}

bool SvcFeed::fresh(uint32_t i) const
{
    if (!row(i))
        return false;
    return !old_.count(std::prev(wins_.upper_bound(i))->first);
}

const SvcRow* SvcFeed::row(uint32_t i) const
{
    if (i >= total_)
        return nullptr;
    auto it = wins_.upper_bound(i);
    if (it == wins_.begin())
        return nullptr;
    --it;
    if (i - it->first >= it->second.size())
        return nullptr;
    return &it->second[i - it->first];
}

bool SvcFeed::covered(const std::set<uint32_t>& offs, uint32_t i, uint32_t& next) const
{
    for (uint32_t o : offs)
        if (o <= i && i - o < kSvcWindow) {
            next = o + kSvcWindow;
            return true;
        }
    return false;
}

std::vector<uint32_t> SvcFeed::wants(uint32_t first, uint32_t last)
{
    std::vector<uint32_t> out;
    if (node_.empty() || err_ != SvcPageErr::None)
        return out;
    if (!known_) {
        seen_first_ = first;
        seen_last_ = last;
        if (out_.empty())
            out.push_back(0);
        return out;
    }
    if (all_) {
        first = 0;
        last = std::min(total_, kAllMax);
        last = last ? last - 1 : 0;
    }
    if (first != seen_first_ || last != seen_last_) {
        failed_.clear();
        seen_first_ = first;
        seen_last_ = last;
    }
    for (uint32_t i = first; i <= last && i < total_;) {
        uint32_t next = i + 1;
        if (fresh(i) || covered(out_, i, next) || covered(failed_, i, next)) {
            i = next;
            continue;
        }
        out.push_back(i);
        out_.insert(i);
        i += kSvcWindow;
    }
    for (uint32_t o : out)
        out_.erase(o);
    return out;
}

void SvcFeed::asked(uint32_t offset, uint32_t ask)
{
    if (ask) {
        out_.insert(offset);
        asks_[ask] = offset;
    } else if (!known_) {
        err_ = SvcPageErr::Refused;
    } else {
        failed_.insert(offset);
    }
}

bool SvcFeed::answer(const SvcPageReply& r)
{
    auto a = asks_.find(r.ask);
    if (a == asks_.end())
        return false;
    uint32_t off = a->second;
    asks_.erase(a);
    out_.erase(off);
    if (r.err != SvcPageErr::None) {
        if (!known_)
            err_ = r.err;
        else
            failed_.insert(off);
        return true;
    }
    known_ = true;
    total_ = std::min(r.total, kSvcPageTotalMax);
    if (r.rows.empty() && off < total_)
        failed_.insert(off);
    if (!r.rows.empty() && off < total_) {
        size_t n = std::min<size_t>(r.rows.size(), total_ - off);
        for (auto it = wins_.begin(); it != wins_.end();)
            it = old_.count(it->first) && it->first < off + n && it->first + it->second.size() > off ? wins_.erase(it)
                                                                                                   : std::next(it);
        wins_[off] = std::vector<SvcRow>(r.rows.begin(), r.rows.begin() + n);
        old_.erase(off);
    }
    for (size_t k = 0; off < total_ && k < r.rows.size() && k < total_ - off; k++) {
        headed_ = headed_ || r.rows[k].kind == SvcRowKind::Header;
        mixed_ = mixed_ || (r.rows[k].kind != SvcRowKind::Header && r.rows[k].kind != SvcRowKind::Track);
    }
    for (auto it = wins_.begin(); it != wins_.end();)
        it = it->first >= total_ ? wins_.erase(it) : std::next(it);
    size_t held = 0;
    for (const auto& w : wins_)
        held += w.second.size();
    while (!all_ && held > kKeep * kSvcWindow && wins_.size() > 1) {
        auto far = wins_.begin();
        for (auto it = wins_.begin(); it != wins_.end(); ++it) {
            uint32_t d = it->first > off ? it->first - off : off - it->first;
            uint32_t fd = far->first > off ? far->first - off : off - far->first;
            if (d > fd)
                far = it;
        }
        held -= far->second.size();
        wins_.erase(far);
    }
    for (auto it = old_.begin(); it != old_.end();)
        it = wins_.count(*it) ? std::next(it) : old_.erase(it);
    return true;
}

bool SvcFeed::all_of(SvcRowKind k) const
{
    auto it = wins_.find(0);
    if (!known_ || total_ == 0 || it == wins_.end() || it->second.empty())
        return false;
    for (const SvcRow& r : it->second)
        if (r.kind != k)
            return false;
    return true;
}

bool SvcFeed::any_of(SvcRowKind k) const
{
    for (const auto& w : wins_)
        for (const SvcRow& r : w.second)
            if (r.kind == k)
                return true;
    return false;
}

std::string svc_state_word(const SvcFeed& f, bool unfinished)
{
    switch (f.err()) {
    case SvcPageErr::NoNetwork:
        return "no network";
    case SvcPageErr::Refused:
        return "unavailable";
    case SvcPageErr::NoCard:
        return unfinished ? "format not finished" : "no card";
    case SvcPageErr::None:
        break;
    }
    if (f.loading())
        return "loading";
    if (f.known() && f.total() == 0)
        return f.search() ? "nothing found" : "nothing here";
    return "";
}

int SvcRows::items() const
{
    if (!feed || (query_row && query.empty()))
        return 0;
    return filtered ? (int)pick.size() : (int)feed->total();
}

std::string SvcRows::status() const
{
    if (!feed || (query_row && query.empty()))
        return "";
    std::string w = svc_state_word(*feed, unfinished);
    if (w.empty() && filtered && feed->known() && pick.empty())
        w = "nothing here";
    return w;
}

int SvcRows::count() const
{
    int n = items();
    return lead() + (grid ? (n + 2) / 3 : n);
}

int SvcRows::cells(int row) const
{
    int r = row - lead();
    if (!grid || r < 0)
        return 1;
    return std::max(1, std::min(3, items() - r * 3));
}

int SvcRows::item(int row, int col) const
{
    int r = row - lead();
    if (r < 0)
        return -1;
    int i = grid ? r * 3 + col : r;
    if (i >= items())
        return -1;
    return filtered ? (int)pick[(size_t)i] : i;
}

void SvcRows::fill(int row, Row& out) const
{
    out.kind = Row::Item;
    out.ring = false;
    if (query_row && row == 0) {
        out.primary = query;
        return;
    }
    if (label(row)) {
        out.kind = Row::Label;
        out.primary = path;
        if (fonts)
            fit_label_path(*fonts, out);
        return;
    }
    if (grid) {
        out.kind = Row::Grid;
        out.ncells = cells(row);
        for (int c = 0; c < out.ncells; c++) {
            int i = item(row, c);
            const SvcRow* r = i >= 0 ? feed->row((uint32_t)i) : nullptr;
            Cell& cell = out.cells[c];
            cell.letter = false;
            cell.accent = false;
            cell.album = 0xFFFFFFFFu;
            cell.title = r ? r->title : "";
            cell.sub = r ? r->subtitle : "";
        }
        return;
    }
    int i = item(row, 0);
    const SvcRow* r = i >= 0 ? feed->row((uint32_t)i) : nullptr;
    if (!r)
        return;
    switch (r->kind) {
    case SvcRowKind::Track: {
        int at = filtered ? row - lead() : i, n = 1;
        bool head = false, gap = false;
        for (int p = at - 1; p >= 0 && !r->number && !head && !gap; p--) {
            const SvcRow* b = filtered ? feed->row(pick[(size_t)p]) : feed->row((uint32_t)p);
            gap = !b;
            head = b && b->kind == SvcRowKind::Header;
            if (b && b->kind == SvcRowKind::Track)
                n++;
        }
        if (r->number)
            out.number = std::to_string(r->number);
        else if (!gap)
            out.number = std::to_string(n);
        else if (!feed->headed() && !feed->mixed())
            out.number = std::to_string(at + 1);
        out.primary = r->title;
        if (!album)
            out.secondary = r->subtitle;
        else if (r->length_ms >= 1000)
            out.trailing = format_time(r->length_ms);
        break;
    }
    case SvcRowKind::Artist:
        out.primary = r->title;
        out.secondary = r->subtitle;
        out.count_line = true;
        break;
    case SvcRowKind::Node:
    case SvcRowKind::Playlist:
    case SvcRowKind::Mix:
        out.primary = r->title;
        out.secondary = r->subtitle;
        out.bold = true;
        break;
    case SvcRowKind::Header:
        out.kind = Row::Divider;
        out.primary = r->title;
        break;
    case SvcRowKind::Album:
    case SvcRowKind::Info:
        out.primary = r->title;
        if (!album)
            out.secondary = r->subtitle;
        break;
    }
}

bool SvcRows::place(uint32_t i, int& row, int& col) const
{
    int at = (int)i;
    if (filtered) {
        auto it = std::find(pick.begin(), pick.end(), i);
        if (it == pick.end())
            return false;
        at = (int)(it - pick.begin());
    }
    row = lead() + (grid ? at / 3 : at);
    col = grid ? at % 3 : 0;
    return row < count();
}

uint64_t SvcRows::key(int row, int col) const
{
    if (row < lead())
        return 1;
    int i = item(row, col);
    const SvcRow* r = i >= 0 ? feed->row((uint32_t)i) : nullptr;
    return mix(mix(3, (uint64_t)i), r ? r->key : 0) | 4;
}

bool SvcRows::find(uint64_t k, int& row, int& col) const
{
    if (lead() && k == 1) {
        row = col = 0;
        return true;
    }
    auto hit = [&](int at, int c) {
        if (key(at, c) != k)
            return false;
        row = at;
        col = c;
        return true;
    };
    if (filtered) {
        for (size_t j = 0; j < pick.size(); j++)
            if (hit(lead() + (int)j, 0))
                return true;
        return false;
    }
    if (!feed)
        return false;
    for (const auto& w : feed->windows())
        for (size_t j = 0; j < w.second.size(); j++) {
            int i = (int)(w.first + j);
            if (hit(lead() + (grid ? i / 3 : i), grid ? i % 3 : 0))
                return true;
        }
    return false;
}

void SvcPage::start()
{
    if (mode_ == Mode::Artist)
        chrome_.measure(fonts_, "artist", {"albums", "songs"});
    bottom_ = content_bottom();
    for (int p = 0; p < kPivotsMax; p++)
        fresh_pane(p);
}

void SvcPage::fresh_pane(int p)
{
    panes_[p] = ListView();
    if (mode_ == Mode::Artist && p == 0)
        return;
    panes_[p].set_fonts(&fonts_, mode_ == Mode::Album ? RowMeasure(track_row_line) : RowMeasure());
}

SvcFeed& SvcPage::cur() { return levels_[mode_ == Mode::Artist ? 0 : (size_t)pivot_].back().feed; }

const SvcFeed& SvcPage::feed() const { return levels_[mode_ == Mode::Artist ? 0 : (size_t)pivot_].back().feed; }

void SvcPage::layout(int p)
{
    SvcRows& m = rows_[p];
    if (mode_ == Mode::Album) {
        tracks_ = m.feed && m.feed->any_of(SvcRowKind::Track);
        attach_rows(m, !panes_[p].model());
        panes_[p].press_rows = true;
        return;
    }
    bool grid = mode_ == Mode::Hub && !m.query_row && m.feed && m.feed->all_of(SvcRowKind::Album);
    bool first = !panes_[p].model();
    if (!first && grid == m.grid)
        return;
    m.grid = grid;
    fx pitch = grid                               ? kept_u(tok::tileRowPitch)
               : mode_ == Mode::Artist && p == 0 ? kept_u(tok::detailRow)
                                                 : sz().rowHeight;
    panes_[p].attach(&m, pitch, pane_top(), bottom_);
    panes_[p].press_rows = true;
    panes_[p].art_rows = mode_ == Mode::Artist && p == 0;
    panes_[p].cell_h = grid ? kept_u(tok::tileCellH) : 0;
    panes_[p].cell_w = grid ? tok::gridTile : 0;
    panes_[p].cell_x = grid ? std::vector<int>{kept_u(tok::gridX), kept_u(tok::gridX + tok::gridTile + tok::gridGap),
                                               kept_u(tok::gridX + 2 * (tok::gridTile + tok::gridGap))}
                            : std::vector<int>{};
}

void SvcPage::refilter()
{
    if (mode_ != Mode::Artist)
        return;
    const SvcFeed& f = levels_[0].back().feed;
    rows_[0].pick.clear();
    rows_[1].pick.clear();
    for (uint32_t i = 0; i < std::min(f.total(), SvcFeed::kAllMax); i++) {
        const SvcRow* r = f.row(i);
        if (r && r->kind == SvcRowKind::Album)
            rows_[0].pick.push_back(i);
        else if (r && r->kind == SvcRowKind::Track)
            rows_[1].pick.push_back(i);
    }
}

void SvcPage::bind(int p, int64_t now, uint64_t key)
{
    SvcRows& m = rows_[p];
    const std::vector<Level>& lv = levels_[mode_ == Mode::Artist ? 0 : (size_t)p];
    m.feed = &lv.back().feed;
    m.fonts = &fonts_;
    if (mode_ == Mode::Hub) {
        m.query_row = p == search_pivot_ && lv.size() == 1;
        m.path.clear();
        for (size_t i = 1; i < lv.size(); i++)
            m.path += (m.path.empty() ? "" : " / ") + lv[i].title;
    }
    layout(p);
    panes_[p].box_l = tok::hubEdge - tok::searchBoxInset;
    panes_[p].box_r = canvas_w() - tok::hubEdge;
    panes_[p].box_h = tok::searchBoxH;
    panes_[p].box_row = m.query_row;
    panes_[p].reset_model(&m, now, key);
    if (!key) {
        if (m.count())
            panes_[p].set_focus(m.label(0) && m.count() > 1 ? 1 : 0, 0, now, false);
        panes_[p].scroll().set(0);
    }
    dirty_ = true;
}

void SvcPage::skip_label(int64_t now)
{
    ListView& p = pane();
    const SvcRows& m = rows_[pivot_];
    if (m.label(p.focus_row()) && m.count() > 1)
        p.set_focus(1, 0, now, false);
}

void SvcPage::retry()
{
    SvcFeed& f = cur();
    if (f.err() == SvcPageErr::None)
        return;
    f.reset(f.node(), f.search(), mode_ == Mode::Artist, f.local());
    refilter();
    pane().invalidate();
    dirty_ = true;
}

void SvcPage::retry_net()
{
    bool any = false;
    for (std::vector<Level>& lv : levels_)
        for (Level& l : lv)
            if (l.feed.err() == SvcPageErr::NoNetwork) {
                l.feed.reset(l.feed.node(), l.feed.search(), mode_ == Mode::Artist, l.feed.local());
                any = true;
            }
    if (!any)
        return;
    refilter();
    for (ListView& p : panes_)
        if (p.model())
            p.invalidate();
    dirty_ = true;
}

void SvcPage::open_hub(const SvcView& v, int64_t now, bool radio)
{
    close();
    id_ = v.id;
    header_ = v.name.empty() ? v.id : v.name;
    title_ = v.name;
    labels_.clear();
    nodes_.clear();
    std::vector<bool> local;
    for (const SvcPivotView& p : v.pivots) {
        if ((int)labels_.size() >= kPivotsMax)
            break;
        labels_.push_back(ascii_lower(p.label));
        nodes_.push_back(p.node);
        local.push_back(p.local);
    }
    if (labels_.empty()) {
        labels_.push_back("home");
        nodes_.push_back("home");
        local.push_back(false);
    }
    std::vector<const char*> names;
    for (const std::string& l : labels_)
        names.push_back(l.c_str());
    chrome_.measure(fonts_, header_.c_str(), names);
    levels_.assign(labels_.size(), std::vector<Level>(1));
    search_pivot_ = -1;
    for (size_t p = 0; p < labels_.size(); p++)
        if (nodes_[p] == "search" && search_pivot_ < 0)
            search_pivot_ = (int)p;
    for (size_t p = 0; p < labels_.size(); p++) {
        bool s = (int)p == search_pivot_;
        levels_[p][0].feed.reset(s ? std::string() : nodes_[p], s, false, local[p]);
        rows_[p] = SvcRows();
        rows_[p].unfinished = unfinished_;
        fresh_pane((int)p);
        bind((int)p, now, 0);
    }
    pivot_ = 0;
    for (size_t p = 0; !v.online && !radio && p < local.size(); p++)
        if (local[p]) {
            pivot_ = (int)p;
            break;
        }
    chrome_.set_active(pivot_);
}

void SvcPage::open_detail(const SvcView& v, const SvcRow& r, int64_t now)
{
    close();
    id_ = v.id;
    title_ = r.title;
    subtitle_ = r.subtitle;
    art_ = r.art;
    row_ = r;
    body_ = stamp_mix({hash64_join(v.id, '\n', r.node), ++opens_});
    levels_.assign(1, std::vector<Level>(1));
    levels_[0][0].feed.reset(r.node, false, mode_ == Mode::Artist, r.flags & svcproto::rowLocal);
    int n = mode_ == Mode::Artist ? 2 : 1;
    for (int p = 0; p < n; p++) {
        rows_[p] = SvcRows();
        rows_[p].unfinished = unfinished_;
        rows_[p].filtered = mode_ == Mode::Artist;
        rows_[p].album = mode_ == Mode::Album;
        fresh_pane(p);
        bind(p, now, 0);
    }
    pivot_ = 0;
    rings_.on = mode_ == Mode::Artist;
    rings_.ring = 0;
    if (mode_ == Mode::Artist)
        chrome_.set_active(0);
}

void SvcPage::close()
{
    id_.clear();
    query_.clear();
    art_.clear();
    row_ = SvcRow();
    body_ = 0;
    tracks_ = false;
    levels_.clear();
    for (int p = 0; p < kPivotsMax; p++) {
        rows_[p] = SvcRows();
        rows_[p].unfinished = unfinished_;
        fresh_pane(p);
    }
    pivot_ = 0;
    want_ = Want::None;
    picked_ = SvcRow();
    picked_item_ = -1;
    touch_down_ = touch_list_ = false;
    rings_.touch = -1;
    reset_presses();
    dirty_ = true;
}

void SvcPage::set_bottom(fx b)
{
    bottom_ = b;
    for (int p = 0; p < kPivotsMax; p++)
        if (panes_[p].model())
            panes_[p].set_bottom(b);
    dirty_ = true;
}

void SvcPage::tick(int64_t now, bool on_top)
{
    (void)now;
    if (!shown() || !send_ || levels_.empty())
        return;
    if (top_level().stale && !on_top)
        return;
    if (top_level().stale)
        refresh();
    SvcFeed& f = cur();
    const ListView& p = pane();
    int first = p.model() ? p.first_visible() : 0, last = p.model() ? p.last_visible() : 0;
    const SvcRows& m = rows_[pivot_];
    int a = std::max(0, m.item(std::max(first, 0), 0)), b = std::max(a, m.item(std::max(last, 0), m.cells(last) - 1));
    for (uint32_t off : f.wants((uint32_t)a, (uint32_t)b)) {
        uint32_t ask = f.search() ? send_->search(id_, f.node(), off, (uint16_t)kSvcWindow)
                                  : send_->page_get(id_, f.node(), off, (uint16_t)kSvcWindow, f.local());
        f.asked(off, ask);
        dirty_ = true;
    }
}

bool SvcPage::answer(const SvcPageReply& r, int64_t now)
{
    if (!shown() || r.id != id_)
        return false;
    for (size_t p = 0; p < levels_.size(); p++)
        for (Level& l : levels_[p]) {
            if (!l.feed.waiting(r.ask))
                continue;
            l.feed.answer(r);
            refilter();
            int n = mode_ == Mode::Artist ? 2 : 1;
            for (int q = 0; q < n; q++) {
                int pv = mode_ == Mode::Artist ? q : (int)p;
                if (rows_[pv].feed != &l.feed)
                    continue;
                int had = panes_[pv].model() ? panes_[pv].model()->count() : 0;
                uint64_t key = had ? panes_[pv].focus_key() : 0;
                bool rings = has_rings();
                pos64 off = panes_[pv].offset();
                bool moved = had && (touch_down_ || panes_[pv].focus_row() || off);
                layout(pv);
                panes_[pv].reset_model(&rows_[pv], now, key);
                if (rows_[pv].label(panes_[pv].focus_row()) && rows_[pv].count() > 1)
                    panes_[pv].set_focus(1, 0, now, false);
                refocus(l, pv, now);
                if (rings != has_rings())
                    rings_land(moved, off);
                panes_[pv].invalidate();
            }
            l.refocus = l.refocus != UINT32_MAX && (l.feed.fresh(l.refocus) || l.feed.total() <= l.refocus)
                            ? UINT32_MAX
                            : l.refocus;
            dirty_ = true;
            return true;
        }
    return false;
}

void SvcPage::rings_land(bool moved, pos64 off)
{
    rings_.on = has_rings() && !moved;
    rings_.ring = 0;
    if (moved)
        pane().scroll().set(off);
}

void SvcPage::changed(const std::string& id, const std::vector<std::string>& nodes)
{
    if (!shown() || id != id_)
        return;
    for (std::vector<Level>& lv : levels_)
        for (Level& l : lv)
            if (!l.feed.search() && std::find(nodes.begin(), nodes.end(), l.feed.node()) != nodes.end())
                l.stale = true;
}

void SvcPage::refresh()
{
    Level& l = top_level();
    l.stale = false;
    const ListView& p = pane();
    const SvcRows& m = rows_[pivot_];
    int i = p.model() && m.count() ? m.item(p.focus_row(), p.focus_col()) : -1;
    const SvcRow* r = i >= 0 ? l.feed.row((uint32_t)i) : nullptr;
    l.refocus = r ? (uint32_t)i : UINT32_MAX;
    l.refocus_key = r ? r->key : 0;
    l.feed.reload();
    refilter();
    pane().invalidate();
    dirty_ = true;
}

void SvcPage::refocus(Level& l, int p, int64_t now)
{
    uint32_t at = l.refocus, n = l.feed.total();
    if (at == UINT32_MAX || !n || (!l.feed.fresh(at) && n > at))
        return;
    uint32_t to = std::min(at, n - 1);
    for (uint32_t c : {at, at + 1, at - 1})
        if (c < n && l.feed.fresh(c) && l.feed.row(c)->key == l.refocus_key) {
            to = c;
            break;
        }
    int row = 0, col = 0;
    if (rows_[p].place(to, row, col))
        panes_[p].set_focus(row, col, now, false);
}

bool SvcPage::up(int64_t now)
{
    if (mode_ != Mode::Hub || levels_.empty() || levels_[(size_t)pivot_].size() < 2)
        return false;
    uint64_t key = levels_[(size_t)pivot_].back().back_key;
    levels_[(size_t)pivot_].pop_back();
    bind(pivot_, now, key);
    return true;
}

void SvcPage::search(const std::string& query, int64_t now)
{
    if (search_pivot_ < 0 || query.empty())
        return;
    query_ = query;
    std::vector<Level>& lv = levels_[(size_t)search_pivot_];
    lv.resize(1);
    lv[0].feed.reset(query, true);
    rows_[search_pivot_].query = query;
    bind(search_pivot_, now, 0);
}

void SvcPage::switch_pivot(int p, int64_t now, int dir)
{
    int n = chrome_.pivots();
    if (n <= 1)
        return;
    p = std::clamp(p, 0, n - 1);
    if (p == pivot_ || mode_ == Mode::Album)
        return;
    bool ready = scratch_.px && motion_.prepared(pane_stamp());
    land();
    reset_presses();
    if (scratch_.px && !ready)
        leave(now);
    pane().scroll().land();
    if (dir == 0)
        dir = loop_dir(pivot_, p, n);
    pivot_ = p;
    chrome_.switch_to(p, now, dir);
    if (scratch_.px)
        motion_.begin(now, dir);
    if (mode_ == Mode::Artist && rows_[p].count() == 0)
        rings_.on = true;
    dirty_ = true;
}

void SvcPage::leave(int64_t now)
{
    Canvas sc(motion_.out());
    Rect area = content_rect();
    sc.set_clip(area);
    if (mode_ != Mode::Hub)
        sc.ground(area, palette(ui_scheme()).bg);
    fonts_.begin_frame(-1);
    draw_content(sc, now, false, false);
    fonts_.begin_frame(kGlyphCap);
    keep_leave(now);
}

void SvcPage::keep_leave(int64_t now)
{
    (void)now;
    motion_.prepare(pane_stamp());
}

void SvcPage::pivot_prepare(int64_t now)
{
    if (scratch_.px && !motion_.active(now) && !motion_.prepared(pane_stamp())) {
        pane().cut_rings(now);
        leave(now);
    }
}

bool SvcPage::pane_covers() const { return panes_[pivot_].model() && (rows_[pivot_].grid || tile_rows()); }

uint64_t SvcPage::cells_art(int row)
{
    const SvcRows& m = rows_[pivot_];
    uint64_t h = 0;
    for (int i = 0; i < m.cells(row); i++) {
        Rect t;
        int side = 0;
        const SvcRow* sr = nullptr;
        if (!tile_at(row, i, t, side, sr) || !sr)
            continue;
        uint32_t gen = 0;
        CoverTile cover = tiles_.service_cover(id_, sr->art, side, &gen);
        h = stamp_text(stamp_mix({h, (uint64_t)cover, gen}), sr->art);
    }
    return h;
}

uint64_t SvcPage::pane_art()
{
    ListView& p = pane();
    uint64_t h = 0;
    if (!pane_covers())
        return h;
    p.settle_view(false);
    for (int r = p.first_visible(), last = p.last_visible(); r <= last; r++)
        h = stamp_mix({h, cells_art(r)});
    return h;
}

uint64_t SvcPage::pane_base() const
{
    const ListView& p = panes_[pivot_];
    return stamp_mix({p.gen(), (uint64_t)pivot_, (uint64_t)rows_[pivot_].count(), (uint64_t)p.offset(),
                      (uint64_t)scheme_gen()});
}

uint64_t SvcPage::pane_stamp()
{
    uint64_t art = pane_art();
    return stamp_mix({pane_base(), art});
}

void SvcPage::pivot_band(int64_t now)
{
    Rect area = content_rect();
    ListView& p = pane();
    const bool covers = pane_covers();
    if (covers)
        p.settle_view(false);
    Rect band = motion_.in_band(area, now, pane_base(), p, [&](int row) { return covers ? cells_art(row) : 0; });
    if (!band.empty()) {
        Canvas sc(motion_.in());
        sc.set_clip(band);
        if (mode_ != Mode::Hub)
            sc.ground(band, palette(ui_scheme()).bg);
        bool keep = retry_;
        retry_ = false;
        uint32_t owed = fonts_.owed_epoch();
        fonts_.begin_frame(-1);
        draw_content(sc, now, false, false);
        fonts_.begin_frame(kGlyphCap);
        motion_.band_done(band, area, !retry_ && fonts_.owed_epoch() == owed);
        retry_ = keep || retry_;
    }
}

void SvcPage::draw_motion(Canvas& c, int64_t now)
{
    pivot_band(now);
    Rect area = content_rect();
    Rect keep = c.clip();
    c.set_clip(area.intersect(keep));
    if (mode_ == Mode::Hub)
        page_ground(c, area, ui_scheme());
    else
        c.ground(area, flat_ground(c, ui_scheme()));
    Rect rs[PivotMotion::kRows];
    int n = pivot_rows(now, rs, PivotMotion::kRows);
    motion_.compose(c, area, rs, n, now, pivot_ground());
    c.set_clip(keep);
}

int SvcPage::pivot_rows(int64_t now, Rect* out, int cap) const
{
    (void)now;
    if (cap < 1)
        return 0;
    out[0] = PivotMotion::row_rect(content_rect(), tok::page_contentTop, canvas_h() - tok::page_contentTop);
    return 1;
}

Thumb SvcPage::pivot_tick(int64_t now)
{
    retry_ = false;
    pivot_band(now);
    drawn_off_ = pane().offset();
    drawn_at_ = now;
    dirty_ = (!motion_.take_serve() && dirty_) || retry_;
    return Thumb{};
}

uint64_t SvcPage::pane_version()
{
    uint64_t h = stamp_mix({pane_stamp(), (uint64_t)(int64_t)pane().focus_row(), (uint64_t)(int64_t)pane().focus_col(),
                            (uint64_t)ready_, (uint64_t)mode_});
    return stamp_text(h, status_);
}

bool SvcPage::tracks(std::vector<SvcRow>& out, uint32_t& start) const
{
    return tracks_from(play_item(), out, start);
}

bool SvcPage::tracks_from(int item, std::vector<SvcRow>& out, uint32_t& start) const
{
    out.clear();
    start = 0;
    if (levels_.empty())
        return false;
    const SvcFeed& f = feed();
    const SvcRows& m = mode_ == Mode::Artist ? rows_[1] : rows_[pivot_];
    auto take = [&](int i, const SvcRow& r) {
        if (r.kind != SvcRowKind::Track)
            return;
        if (i == item)
            start = (uint32_t)out.size();
        out.push_back(r);
    };
    if (m.filtered) {
        for (uint32_t i : m.pick)
            if (const SvcRow* r = f.row(i))
                take((int)i, *r);
    } else {
        for (const auto& w : f.windows())
            for (size_t j = 0; j < w.second.size(); j++)
                take((int)(w.first + j), w.second[j]);
    }
    return !out.empty();
}

bool SvcPage::whole(int item) const
{
    if (levels_.empty())
        return true;
    const SvcFeed& f = feed();
    if (f.search() || (mode_ == Mode::Hub && f.mixed()) || item >= (int)SvcFeed::kAllMax)
        return true;
    for (uint32_t i = 0; i < std::min(f.total(), SvcFeed::kAllMax); i++)
        if (!f.fresh(i))
            return false;
    return true;
}

std::string SvcPage::list_name() const
{
    if (mode_ != Mode::Hub || levels_.empty())
        return title_;
    const std::vector<Level>& lv = levels_[(size_t)pivot_];
    return lv.size() > 1 ? lv.back().title : labels_[(size_t)pivot_];
}

bool SvcPage::sheet_row(SvcRow& out, int& item) const
{
    if (levels_.empty() || (mode_ == Mode::Artist && rings_.on))
        return false;
    if (mode_ == Mode::Album && (on_rings() || head_pressed())) {
        out = row_;
        item = -1;
        return !row_.node.empty();
    }
    const ListView& p = pane();
    const SvcRows& m = rows_[pivot_];
    item = p.model() && m.count() ? m.item(p.focus_row(), p.focus_col()) : -1;
    const SvcRow* r = item >= 0 ? feed().row((uint32_t)item) : nullptr;
    if (!r)
        return false;
    bool list = r->kind == SvcRowKind::Album || r->kind == SvcRowKind::Playlist || r->kind == SvcRowKind::Mix ||
                (r->kind == SvcRowKind::Node && (r->flags & svcproto::rowDownloaded));
    if (r->kind != SvcRowKind::Track && (!list || r->node.empty()))
        return false;
    out = *r;
    return true;
}

bool SvcPage::selection(std::vector<uint32_t>& tracks, uint32_t& start) const
{
    tracks.clear();
    start = 0;
    return false;
}

void SvcPage::set_library(std::shared_ptr<const Snapshot> s, int64_t now)
{
    (void)now;
    snap_ = std::move(s);
}

const SvcRow* SvcPage::open_row(int row, int col, Want& w)
{
    w = Want::None;
    SvcRows& m = rows_[pivot_];
    if ((m.query_row && row == 0) || m.label(row))
        return nullptr;
    int i = m.item(row, col);
    const SvcRow* r = i >= 0 ? cur().row((uint32_t)i) : nullptr;
    if (!r || r->node.empty())
        return nullptr;
    if (r->kind == SvcRowKind::Album && mode_ != Mode::Album)
        w = Want::Album;
    else if (r->kind == SvcRowKind::Artist && mode_ == Mode::Hub)
        w = Want::Artist;
    return w == Want::None ? nullptr : r;
}

DetailPage::Act SvcPage::pick(int row, int col, int64_t now)
{
    want_ = Want::None;
    SvcRows& m = rows_[pivot_];
    if (m.query_row && row == 0) {
        want_ = Want::Search;
        return Act::Open;
    }
    if (m.label(row)) {
        retry();
        return Act::None;
    }
    int i = m.item(row, col);
    const SvcRow* r = i >= 0 ? cur().row((uint32_t)i) : nullptr;
    if (!r)
        return Act::None;
    picked_ = *r;
    picked_item_ = i;
    switch (r->kind) {
    case SvcRowKind::Track:
        want_ = Want::Play;
        return Act::Play;
    case SvcRowKind::Album:
    case SvcRowKind::Artist: {
        Want w = Want::None;
        if (!open_row(row, col, w))
            return Act::None;
        want_ = w;
        return Act::Open;
    }
    case SvcRowKind::Node:
    case SvcRowKind::Playlist:
    case SvcRowKind::Mix: {
        if (r->node.empty() || mode_ != Mode::Hub || levels_[(size_t)pivot_].size() >= kLevelsMax)
            return Act::None;
        Level l;
        l.feed.reset(r->node, false, false, r->flags & svcproto::rowLocal);
        l.back_key = pane().focus_key();
        l.title = r->title;
        levels_[(size_t)pivot_].push_back(std::move(l));
        bind(pivot_, now, 0);
        return Act::None;
    }
    case SvcRowKind::Header:
    case SvcRowKind::Info:
        return Act::None;
    }
    return Act::None;
}

fx SvcPage::pane_top() const { return mode_ == Mode::Hub ? tok::page_contentTop : kept_u(tok::detailRowsTop); }

Rect SvcPage::content_rect() const
{
    if (mode_ == Mode::Album)
        return AlbumBody::content_rect();
    return {0, px(pane_top()), canvas_px(), px(content_bottom())};
}

void SvcPage::leave_bands(std::vector<Rect>& r, std::vector<Part>& p) const
{
    if (mode_ == Mode::Album)
        AlbumBody::leave_bands(r, p);
    if (mode_ != Mode::Artist)
        return;
    int top = -1;
    name_dy(&top);
    detail_leave_bands(px(pane_top()), top, pane(), rings_.on ? rings_.ring : -1, !rings_.on, r, p);
}

const Image* SvcPage::art_pick(int side, bool large_first)
{
    (void)side;
    (void)large_first;
    return tiles_.service(id_, art_, std_px(tok::tileL), SvcArtPrio::Tile);
}

const Image* SvcPage::art_held(int side, uint32_t& gen, bool touch)
{
    if (touch)
        tiles_.service(id_, art_, side, SvcArtPrio::Tile);
    return tiles_.service_held(id_, art_, side, gen);
}

void SvcPage::draw_state(Canvas& c)
{
    const ListView& p = pane();
    std::string status = rows_[pivot_].status();
    if (!status.empty())
        draw_line(c, p.row_top(0), status, p.view_px());
}

DetailPage::Act SvcPage::ring_act()
{
    want_ = rings_.ring == 0 ? Want::Play : rings_.ring == 1 ? Want::Add : Want::Shuffle;
    picked_item_ = -1;
    return AlbumBody::ring_act();
}

Rect SvcPage::act_press(Canvas& c, int64_t now)
{
    if (mode_ != Mode::Artist)
        return {};
    int64_t at = act_press_at(rings_.on ? rings_.press[rings_.ring] : pane().presses().on.p, now);
    std::vector<Rect> r;
    std::vector<Part> p;
    leave_bands(r, p);
    Rect band = press_band_of(r, p);
    if (!rings_.on)
        band = band.intersect(content_rect());
    if (at < 0 || band.empty())
        return {};
    Rect keep = c.clip();
    c.set_clip(band);
    c.fill(band, palette(ui_scheme()).bg);
    if (rings_.on)
        draw_artist_rings(c, at, false);
    else
        draw_content(c, at, false, false);
    c.set_clip(keep);
    return band;
}

void SvcPage::draw_grid_row(Canvas& c, const Row& r, int top, int row, bool hide_focus, int64_t now)
{
    ListView& p = pane();
    for (int i = 0; i < r.ncells; i++) {
        const Cell& cell = r.cells[i];
        int x = px(p.cell_x[(size_t)i]);
        Scope scope(Fit::Std, "svc.grid");
        int tile = std_px(tok::gridTile);
        bool focused = !hide_focus && row == p.focus_row() && i == p.focus_col();
        Rect t{x, top, x + tile, top + tile};
        int item = rows_[pivot_].item(row, i);
        const SvcRow* sr = item >= 0 ? feed().row((uint32_t)item) : nullptr;
        CoverTile cover = CoverTile::Wait;
        const Image* img = sr ? tiles_.service(id_, sr->art, tile, SvcArtPrio::Tile, &cover, t) : nullptr;
        if (sr && !twin_)
            art_cells_.push_back({t, tile, 0xFFFFFFFFu, sr->art, !img});
        PageInk ink(c, InkRole::Tile, kPgTile, tile_line(t));
        if (!draw_art_tile(c, fonts_, img, cover == CoverTile::None, cell.title, t, focused ? px(tok::focus_border) : 0,
                           role::boxCaptionLib, tok::boxLines >> kFxBits))
            retry_ = true;
        if (img)
            glow_holes_.push_back(t);
        fx frame = p.press_frame(row, i, now);
        if (frame > 0) {
            GlowRec g = tile_glow(img, cover == CoverTile::None, t, frame);
            g.clip = c.clip();
            glows_.push_back(g);
        }
        if (!draw_caption(c, fonts_, cell, t, focused))
            retry_ = true;
    }
}

void SvcPage::draw_album_row(Canvas& c, const SvcRow* r, int top, int row, int64_t now, bool focused, fx frame)
{
    Scope scope(Fit::Std, "svc.albums");
    int side = std_px(tok::tileL), x = px(tok::hubEdge);
    Rect art{x, top, x + side, top + side};
    CoverTile cover = CoverTile::Wait;
    const Image* img = r ? tiles_.service(id_, r->art, side, SvcArtPrio::Tile, &cover, art) : nullptr;
    if (r && !twin_)
        art_cells_.push_back({art, side, 0xFFFFFFFFu, r->art, !img});
    PageInk tile(c, InkRole::Tile, kPgTile, tile_line(art));
    if (!draw_art_tile(c, fonts_, img, r && cover == CoverTile::None, r ? r->title : std::string(), art, 0,
                       role::boxCaptionLib, tok::boxLines >> kFxBits))
        retry_ = true;
    if (img)
        glow_holes_.push_back(art);
    if (frame > 0) {
        GlowRec g = tile_glow(img, r && cover == CoverTile::None, art, frame);
        g.clip = c.clip();
        glows_.push_back(g);
    }
    int ring = px(tok::detailRing);
    PageInk play(c, InkRole::Plane, kPgRing, top);
    draw_ring(c, "play", x + side - px(tok::detailRingInset) - ring / 2, top + px(tok::detailRingInset) + ring / 2, ring,
              focused);
    if (!r)
        return;
    TileText& tt = kept_tile_;
    if (!album_text(*r, top, tt))
        retry_ = true;
    int tx = tt.x64 / 64;
    fx al = rings_.on ? tok::alpha_high : pane().row_alpha(row, now, tok::alpha_full, tok::alpha_high);
    Rect clip = tt.clip;
    fx pitch = tok::detailTitlePitch;
    fx sub = tok::detailSubPitch;
    PageInk title(c, InkRole::Plane, kPgTitle, top);
    PressGlow* glow = pane().glow(row, now);
    if (glow && !glow->draw(c, fonts_, glow_text(tt), tt.n, clip, {}, now))
        retry_ = true;
    for (size_t i = 0; i < tt.n; i++)
        if (!draw_tile_line(c, tt, i, alpha256(al), kWhite))
            retry_ = true;
    PageInk under(c, InkRole::Sub, kPgSub, top);
    int n = std::max<int>(1, (int)tt.n);
    TextStyle ws = role::detailSub.style();
    grow_runs(lift_runs_, 1);
    size_t line = 0;
    for (const auto& w : kept_lines(fonts_, ws, r->subtitle, (clip.x1 - tx) * 64, (size_t)kRowLines)) {
        int base = top + px(tok::detailTitleDrop + (n - 1) * pitch + (fx)(++line) * sub);
        line_run(lift_runs_[0], fonts_, ws, r->subtitle, w.first, w.second);
        if (!draw_run(c, fonts_, lift_runs_[0], tx * 64, base, alpha256(role::detailSub.alpha), clip, kWhite))
            retry_ = true;
    }
}

bool SvcPage::album_text(const SvcRow& r, int top, TileText& t)
{
    t.reset();
    t.ts = role::detailTitle.style();
    int tx = px(tok::detailTextX), right = px(canvas_w() - tok::hubEdge);
    wrap_tile(t, r.title, (right - tx) * 64);
    t.x64 = tx * 64;
    t.clip = Rect{tx, top, right, top + px(tok::detailRow)};
    t.hi = tok::alpha_full;
    t.lo = tok::alpha_high;
    t.steps = !rings_.on;
    t.glows = true;
    return lift_tile(t, top);
}

bool SvcPage::tile_text(int row, int top, int64_t now, TileText& t)
{
    (void)now;
    int item = tile_rows() ? rows_[pivot_].item(row, 0) : -1;
    const SvcRow* r = item >= 0 ? feed().row((uint32_t)item) : nullptr;
    if (!r)
        return false;
    Scope scope(Fit::Std, "svc.albums");
    return album_text(*r, top, t);
}

bool SvcPage::tile_at(int row, int col, Rect& t, int& side, const SvcRow*& sr)
{
    ListView& p = pane();
    const SvcRows& m = rows_[pivot_];
    if ((!m.grid && !tile_rows()) || m.label(row) || row < p.first_visible() || row > p.last_visible() ||
        row >= m.count() || col < 0 || col >= m.cells(row))
        return false;
    int top = p.row_px(row), x = m.grid ? px(p.cell_x[(size_t)col]) : 0;
    if (m.grid) {
        Scope scope(Fit::Std, "svc.grid");
        side = std_px(tok::gridTile);
    } else {
        Scope scope(Fit::Std, "svc.albums");
        side = std_px(tok::tileL);
        x = px(tok::hubEdge);
    }
    t = Rect{x, top, x + side, top + side};
    int item = m.item(row, col);
    sr = item >= 0 ? feed().row((uint32_t)item) : nullptr;
    return true;
}

bool SvcPage::cell_glow(int row, int col, bool focused, fx level, GlowRec& g)
{
    (void)focused;
    Rect t;
    int side = 0;
    const SvcRow* sr = nullptr;
    if (!tile_at(row, col, t, side, sr))
        return false;
    g = tile_glow(nullptr, sr && tiles_.service_cover(id_, sr->art, side) == CoverTile::None, t, level);
    g.clip = content_rect();
    return true;
}

void SvcPage::glow_holes(std::vector<Rect>& out)
{
    out.clear();
    ListView& p = pane();
    for (int r = p.first_visible(); r <= p.last_visible(); r++)
        for (int i = 0; i < rows_[pivot_].cells(r); i++) {
            Rect t;
            int side = 0;
            const SvcRow* sr = nullptr;
            if (tile_at(r, i, t, side, sr) && sr && tiles_.service_cover(id_, sr->art, side) == CoverTile::Ready)
                out.push_back(t);
        }
}

uint64_t SvcPage::row_art(int row)
{
    Rect t;
    int side = 0;
    const SvcRow* sr = nullptr;
    if (!tile_rows() || !tile_at(row, 0, t, side, sr) || !sr)
        return 0;
    uint32_t gen = 0;
    CoverTile cover = tiles_.service_cover(id_, sr->art, side, &gen);
    return stamp_text(stamp_mix({(uint64_t)cover, gen}), sr->art);
}

Rect SvcPage::focus_box(int row, int col)
{
    ListView& p = pane();
    const SvcRows& m = rows_[pivot_];
    if (!m.grid || m.label(row) || row < 0 || row >= m.count() || col < 0 || col >= m.cells(row))
        return p.row_rect(row, 0);
    int x = px(p.cell_x[(size_t)col]), top = p.row_px(row);
    Scope scope(Fit::Std, "svc.grid");
    int tile = std_px(tok::gridTile);
    Rect t{x, top, x + tile, top + tile};
    Rect cap{x, t.y1, t.x1, t.y1 + px(tok::tileCaptionBand)};
    return t.grow(px(tok::focus_border)).unite(cap);
}

void SvcPage::draw_rows(Canvas& c, int64_t now, bool hide_focus)
{
    ListView& p = pane();
    int n = p.model() ? p.model()->count() : 0;
    std::string status = rows_[pivot_].status();
    if (!status.empty())
        draw_line(c, p.row_top(rows_[pivot_].lead()), status, p.view_px());
    if (n == 0)
        return;
    const SvcRows& m = rows_[pivot_];
    bool focus_shown = !hide_focus && !(mode_ == Mode::Artist && rings_.on) && !m.grid && !m.label(p.focus_row());
    glows_.clear();
    glow_holes_.clear();
    p.settle_view();
    for (int r = p.first_visible(); r <= p.last_visible(); r++) {
        int top = p.row_px(r);
        Row& row = p.slot(r);
        if (row.kind == Row::Grid) {
            draw_grid_row(c, row, top, r, hide_focus, now);
            continue;
        }
        if (row.kind == Row::Label) {
            if (!draw_label_row(c, fonts_, row, top))
                retry_ = true;
            continue;
        }
        if (mode_ == Mode::Artist && pivot_ == 0) {
            int i = m.item(r, 0);
            draw_album_row(c, i >= 0 ? feed().row((uint32_t)i) : nullptr, top, r, now,
                           focus_shown && r == p.focus_row(), p.press_frame(r, 0, now));
            continue;
        }
        fx a = mode_ == Mode::Artist && rings_.on
                   ? p.row_flat(r, tok::type_listPrimary_alphaDim)
                   : p.row_alpha(r, now, tok::type_listPrimary_alpha, tok::type_listPrimary_alphaDim);
        if (m.query_row && r == 0) {
            if (!draw_search_box(c, fonts_, m.query, top, p.box_l, p.box_r, a, p.glow(r, now), now, row.hide))
                retry_ = true;
            continue;
        }
        if (!draw_list_row(c, fonts_, &glyphs_, row, top, a, focus_shown && r == p.focus_row(), p.glow(r, now), now))
            retry_ = true;
    }
    draw_press_glows(c, glows_, glow_holes_);
}

bool SvcPage::shows_art(const std::string& id, const std::string& ref) const
{
    if (id != id_ || ref.empty())
        return false;
    if (art_ == ref)
        return true;
    for (const std::vector<Level>& lv : levels_)
        for (const Level& l : lv)
            for (const auto& w : l.feed.windows())
                for (const SvcRow& r : w.second)
                    if (r.art == ref)
                        return true;
    return false;
}

void SvcPage::draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered)
{
    if (mode_ == Mode::Album) {
        AlbumBody::draw_content(c, now, hide_focus, covered);
        return;
    }
    if (!twin_)
        art_cells_.clear();
    if (mode_ == Mode::Hub)
        page_ground(c, content_rect(), ui_scheme());
    draw_rows(c, now, hide_focus);
}

void SvcPage::list_live(int64_t now)
{
    (void)now;
    if (mode_ == Mode::Album)
        return;
    art_cells_.clear();
    ListView& p = pane();
    if (!p.model() || p.model()->count() == 0)
        return;
    const SvcRows& m = rows_[pivot_];
    p.settle_view();
    for (int r = p.first_visible(); r <= p.last_visible(); r++) {
        int top = p.row_px(r);
        Row& row = p.slot(r);
        if (row.kind == Row::Grid) {
            for (int i = 0; i < row.ncells; i++) {
                int x = px(p.cell_x[(size_t)i]);
                Scope scope(Fit::Std, "svc.grid");
                int tile = std_px(tok::gridTile), item = m.item(r, i);
                const SvcRow* sr = item >= 0 ? feed().row((uint32_t)item) : nullptr;
                if (!sr)
                    continue;
                tiles_.service(id_, sr->art, tile, SvcArtPrio::Tile);
                art_cells_.push_back({Rect{x, top, x + tile, top + tile}, tile, 0xFFFFFFFFu, sr->art});
            }
        } else if (row.kind != Row::Label && mode_ == Mode::Artist && pivot_ == 0) {
            int item = m.item(r, 0);
            const SvcRow* sr = item >= 0 ? feed().row((uint32_t)item) : nullptr;
            if (!sr)
                continue;
            Scope scope(Fit::Std, "svc.albums");
            int side = std_px(tok::tileL), x = px(tok::hubEdge);
            tiles_.service(id_, sr->art, side, SvcArtPrio::Tile);
            art_cells_.push_back({Rect{x, top, x + side, top + side}, side, 0xFFFFFFFFu, sr->art});
        }
    }
}

void SvcPage::draw_artist_rings(Canvas& c, int64_t now, bool hide_focus)
{
    Scope scope(Fit::Std, "svc.block");
    int ring = px(tok::detailBlockRing);
    PageInk ink(c, InkRole::Plane, kPgRing);
    rings_.draw(c, glyphs_, px(tok::detailRingTop) + ring / 2, ring, rings_.on && !hide_focus ? rings_.ring : -1, now,
                !rest_);
}

int SvcPage::ring_press(int64_t now, int focus, RingAt* at, fx* lit, int cap)
{
    if (mode_ == Mode::Album)
        return AlbumBody::ring_press(now, focus, at, lit, cap);
    if (mode_ != Mode::Artist)
        return 0;
    Scope scope(Fit::Std, "svc.block");
    int ring = px(tok::detailBlockRing);
    return rings_.lit_row(px(tok::detailRingTop) + ring / 2, ring, focus, now, at, lit, cap);
}

bool SvcPage::focus_ring(int row, RingAt& at)
{
    Rect t;
    int side = 0;
    const SvcRow* sr = nullptr;
    if (!tile_rows() || !tile_at(row, 0, t, side, sr))
        return false;
    Scope scope(Fit::Std, "svc.albums");
    at.d = px(tok::detailRing);
    at.stroke = px(tok::ringStrokeFocused);
    at.cx = t.x0 + side - px(tok::detailRingInset) - at.d / 2;
    at.cy = t.y0 + px(tok::detailRingInset) + at.d / 2;
    at.clip = content_rect();
    return true;
}

void SvcPage::block_rings(Canvas& c, int dy, bool focused)
{
    Scope scope(Fit::Std, "svc.block");
    int ring = px(tok::detailBlockRing);
    rings_.draw(c, glyphs_, px(tok::detailRingTop) + ring / 2 + dy, ring, focused ? rings_.ring : -1, 0, false);
}

Rect SvcPage::ring_band() const
{
    Scope scope(Fit::Std, "svc.block");
    int top = px(tok::detailRingTop);
    return Rect{0, top, kPortraitW, top + px(tok::detailBlockRing) + 2};
}

Rect SvcPage::ring_area() const
{
    if (mode_ == Mode::Album)
        return AlbumBody::ring_area();
    Scope scope(Fit::Std, "svc.block");
    int top = px(tok::detailRingTop), h = ring_halo(px(tok::detailBlockRing)) + 1;
    return Rect{0, top - h, kPortraitW, top + px(tok::detailBlockRing) + h};
}

Rect SvcPage::draw_press(Canvas& c, int64_t now)
{
    if (mode_ == Mode::Album)
        return AlbumBody::draw_press(c, now);
    Rect area = ring_area();
    Rect keep = c.clip();
    c.set_clip(area);
    c.fill(area, palette(ui_scheme()).bg);
    draw_artist_rings(c, now, false);
    c.set_clip(keep);
    return area;
}

int SvcPage::block_bands(Rect* out, int cap) const
{
    if (mode_ != Mode::Artist || cap < 2)
        return 0;
    out[0] = name_band().unite(name_prev_).intersect(kScreen);
    out[1] = ring_band();
    return 2;
}

bool SvcPage::block_draw(Canvas& c, bool focused)
{
    Rect keep = c.clip();
    if (focused) {
        Rect rb = ring_band(), r{0, 0, kPortraitW, rb.y1 - rb.y0};
        c.set_clip(r.intersect(keep));
        c.ground(r, flat_ground(c, ui_scheme()));
        bool ok = draw_name(c, -rb.y0);
        block_rings(c, -rb.y0, true);
        c.set_clip(keep);
        return ok;
    }
    Rect bs[2];
    int n = block_bands(bs, 2);
    bool ok = true;
    for (int i = 0; i < n; i++) {
        c.set_clip(bs[i].intersect(keep));
        c.ground(bs[i], flat_ground(c, ui_scheme()));
        ok = draw_name(c, 0) && ok;
        block_rings(c, 0, false);
    }
    c.set_clip(keep);
    return ok;
}

uint64_t SvcPage::block_version() const
{
    return stamp_text(stamp_mix({(uint64_t)mode_, (uint64_t)ui_scheme()}), title_);
}

std::string SvcPage::name_line() const
{
    return one_line(fonts_, role::detailName.style(), title_, kPortraitW * 64 - to64(tok::hubEdge));
}

Rect SvcPage::name_band() const
{
    const LineEdge& e = name_edge_.at(fonts_, role::detailName.style(), name_line().c_str());
    int nb = px(tok::detailNameBaseline) + std::max(0, name_dy());
    return Rect{0, nb - e.up - 1, canvas_px(), nb + e.down}.intersect(kScreen);
}

bool SvcPage::draw_name(Canvas& c, int dy, int dx)
{
    if (mode_ != Mode::Artist)
        return true;
    int d = name_dy();
    PageInk ink(c, InkRole::Plane, kPgTitle);
    bool ok = draw_clipped(c, fonts_, role::detailName.style(), name_line(), to64(tok::hubEdge) + dx * 64,
                           px(tok::detailNameBaseline) + std::max(0, d) + dy, alpha256(role::detailName.alpha),
                           {px(tok::hubEdge) + dx, 0, canvas_px() + dx, kPortraitH}, {}, kWhite);
    return ok && d >= 0;
}

int SvcPage::name_dy(int* top) const
{
    return mode_ == Mode::Artist ? name_drop(fonts_, chrome_, name_line(), top) : 0;
}

void SvcPage::render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered)
{
    if (mode_ == Mode::Album) {
        AlbumBody::render(c, now, bare, hide_focus, covered);
        return;
    }
    bool was = retry_;
    retry_ = false;
    c.set_clip(kScreen);
    if (mode_ == Mode::Hub)
        page_ground(c, kScreen, ui_scheme());
    else
        c.ground(kScreen, flat_ground(c, ui_scheme()));
    if (!bare && !chrome_.draw(c, fonts_, now))
        retry_ = true;
    c.set_clip(kScreen);
    if (mode_ == Mode::Artist) {
        if (!draw_name(c, 0))
            retry_ = true;
        draw_artist_rings(c, now, hide_focus);
    }
    c.set_clip(content_rect());
    if (motion_.active(now) && !rest_)
        draw_motion(c, now);
    else
        draw_content(c, now, hide_focus, covered);
    if (twin_) {
        retry_ = was;
        c.set_clip(kScreen);
        return;
    }
    paint_thumb(c, now);
    drawn_off_ = pane().offset();
    c.set_clip(kScreen);
    drawn_at_ = now;
    dirty_ = retry_ || motion_.active(now) || chrome_.repaints(now);
}

void SvcPage::key_down(int64_t now)
{
    if (mode_ == Mode::Album) {
        AlbumBody::key_down(now);
        return;
    }
    if (motion_.active(now))
        land(motion_.kept());
    key_held_ = true;
    if (mode_ == Mode::Artist && rings_.on)
        rings_.press[rings_.ring].down(now);
    else
        DetailPage::key_down(now);
}

DetailPage::Act SvcPage::album_event(const Event& e, int64_t now)
{
    if (e.kind == Ev::KnobSelect && !rows_[pivot_].count()) {
        retry();
        return Act::None;
    }
    if (e.kind == Ev::TouchMove && touch_down_ && !rows_[pivot_].count() && !touch_tap(touch_x_, touch_y_, e.x, e.y)) {
        cancel_touch();
        return Act::None;
    }
    bool list = e.kind == Ev::TouchUp && touch_down_ && touch_list_;
    Act a = AlbumBody::event(e, now);
    if (list && a == Act::None && touch_tap(touch_x_, touch_y_, e.x, e.y))
        retry();
    return a;
}

DetailPage::Act SvcPage::event(const Event& e, int64_t now)
{
    if (!shown())
        return Act::None;
    if (mode_ == Mode::Album)
        return album_event(e, now);
    if (motion_.lands(e, now))
        land(motion_.kept());
    if (motion_.active(now))
        return Act::None;
    ListView& p = pane();
    int n = p.model() ? p.model()->count() : 0;
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw: {
        int d = e.kind == Ev::KnobCw ? 1 : -1;
        was_ring_ = -1;
        if (mode_ != Mode::Artist) {
            p.move(d, now);
            skip_label(now);
            return Act::None;
        }
        if (rings_.on && d > 0 && rings_.ring < 2) {
            rings_.turn(rings_.ring + 1, key_held_, now);
        } else if (rings_.on && d > 0 && n > 0) {
            rings_.on = false;
            p.ensure_visible(now);
            if (key_held_) {
                rings_.press[rings_.ring].cancel(now);
                p.key_down(now);
            }
        } else if (!rings_.on && d < 0 && p.focus_row() == 0) {
            rings_.on = true;
            rings_.ring = 2;
            if (key_held_) {
                p.key_up(now);
                rings_.press[rings_.ring].down(now);
            }
        } else if (!rings_.on) {
            p.move(d, now);
            return Act::None;
        } else if (rings_.on && d < 0 && rings_.ring > 0) {
            rings_.turn(rings_.ring - 1, key_held_, now);
        } else {
            return Act::None;
        }
        dirty_ = true;
        return Act::None;
    }
    case Ev::KnobSelect:
        if (mode_ == Mode::Artist && rings_.on) {
            want_ = rings_.ring == 0 ? Want::Play : rings_.ring == 1 ? Want::Add : Want::Shuffle;
            picked_item_ = -1;
            return rings_.ring == 0 ? Act::Play : rings_.ring == 1 ? Act::Add : Act::Shuffle;
        }
        if (!n) {
            retry();
            return Act::None;
        }
        return pick(p.focus_row(), p.focus_col(), now);
    case Ev::TouchDown: {
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_list_ = e.y >= pane_top();
        was_on_ = rings_.on;
        was_ring_ = mode_ == Mode::Artist ? rings_.ring : -1;
        rings_.touch = mode_ == Mode::Artist && !touch_list_ ? rings_.hit(e.x, e.y) : -1;
        if (rings_.touch >= 0) {
            rings_.on = true;
            rings_.ring = rings_.touch;
            rings_.press[rings_.ring].down(now);
            dirty_ = true;
        } else if (touch_list_) {
            p.press(e.x, e.y, e.ms, now);
            if (mode_ == Mode::Artist && rings_.on && p.pressed()) {
                rings_.on = false;
                ring_flip_ = true;
            }
        }
        return Act::None;
    }
    case Ev::TouchMove:
        if (touch_list_)
            p.move_touch(e.x, e.y, e.ms, now);
        if (rings_.touch >= 0 && !touch_tap(touch_x_, touch_y_, e.x, e.y))
            rings_.press[rings_.touch].cancel(now);
        return Act::None;
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        if (touch_list_) {
            touch_list_ = false;
            int row = -1, col = 0;
            if (p.release(e.x, e.y, e.ms, now, row, col) && row >= 0)
                return pick(row, col, now);
            if (touch_tap(touch_x_, touch_y_, e.x, e.y))
                retry();
            return Act::None;
        }
        int i = rings_.touch;
        bool tap = touch_tap(touch_x_, touch_y_, e.x, e.y);
        rings_.touch = -1;
        if (i >= 0 && tap)
            rings_.press[i].tap(now);
        else if (i >= 0)
            rings_.press[i].cancel(now);
        if (!tap)
            return Act::None;
        if (i >= 0) {
            dirty_ = true;
            want_ = i == 0 ? Want::Play : i == 1 ? Want::Add : Want::Shuffle;
            picked_item_ = -1;
            return i == 0 ? Act::Play : i == 1 ? Act::Add : Act::Shuffle;
        }
        int pv = chrome_.pivot_hit(touch_x_, touch_y_);
        if (pv >= 0) {
            switch_pivot(pv, now, 1);
            return Act::None;
        }
        if (chrome_.header_hit(touch_x_, touch_y_))
            return up(now) ? Act::None : Act::Back;
        return Act::None;
    }
    default:
        return Act::None;
    }
}

}
