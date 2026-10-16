#include "hub.h"

#include <algorithm>

#include "../lib/library.h"
#include "../lib/util.h"
#include "accent.h"
#include "pages.h"
#include "roles.h"

namespace fd {

namespace {

constexpr uint32_t kDiv = 0x80000000u;
constexpr uint64_t kLetterKey = 1ull << 63;

const char* kPivotNames[kPivots] = {"artists", "albums", "songs", "genres", "playlists", "folders"};

constexpr int to64(fx u) { return (to_px(u) + 512) >> 10; }

int px64(pos64 u) { return (int)((((u * tok::u) >> kFxBits) + kHalf) >> kFxBits); }

std::string count_label(uint32_t n, const char* one, const char* many)
{
    return std::to_string(n) + " " + (n == 1 ? one : many);
}

}

std::string fit_path(const std::string& path, int max64, const std::string& dots,
                     const std::function<int(const std::string&)>& width64)
{
    if (width64(path) <= max64)
        return path;
    for (size_t at = path.find(" / "); at != std::string::npos; at = path.find(" / ", at + 3)) {
        std::string s = dots + path.substr(at);
        if (width64(s) <= max64)
            return s;
    }
    size_t last = path.rfind(" / ");
    return last == std::string::npos ? path : path.substr(last + 3);
}

namespace {

class Sectioned : public SectionModel {
public:
    explicit Sectioned(std::shared_ptr<const Snapshot> s) : s_(std::move(s)) { std::fill(first_, first_ + kSectionCount, -1); }
    int count() const override { return (int)rows_.size(); }
    bool has(int sec) const override { return sec >= 0 && sec < kSectionCount && first_[sec] >= 0; }
    int row_of(int sec) const override { return has(sec) ? first_[sec] : -1; }
    bool is_letter(int row, int) const override { return row >= 0 && row < count() && (rows_[row] & kDiv); }
    bool find(uint64_t key, int& row, int& col) const override
    {
        for (int r = 0; r < count(); r++)
            if (this->key(r, 0) == key) {
                row = r;
                col = 0;
                return true;
            }
        return false;
    }

protected:
    void push(int sec, uint32_t v, int& prev)
    {
        if (sec != prev) {
            if (first_[sec] < 0)
                first_[sec] = (int)rows_.size();
            rows_.push_back(kDiv | (uint32_t)sec);
            prev = sec;
        }
        rows_.push_back(v);
    }

    std::shared_ptr<const Snapshot> s_;
    std::vector<uint32_t> rows_;
    int first_[kSectionCount];
};

class ArtistModel : public Sectioned {
public:
    explicit ArtistModel(std::shared_ptr<const Snapshot> s) : Sectioned(std::move(s))
    {
        int prev = -1;
        for (uint32_t i = 0; i < s_->artists(); i++) {
            uint32_t a = s_->artist_order(i);
            push(s_->artist(a).section, a, prev);
        }
    }
    void fill(int row, Row& out) const override
    {
        uint32_t v = rows_[row];
        if (v & kDiv) {
            out.kind = Row::Divider;
            out.primary = section_letter((int)(v & ~kDiv));
            return;
        }
        const LibArtist& a = s_->artist(v);
        out.kind = Row::Item;
        out.primary = s_->str(a.name);
        out.secondary = count_label(a.albums, "album", "albums") + ", " + count_label(a.count, "song", "songs");
        out.count_line = true;
    }
    uint64_t key(int row, int) const override
    {
        uint32_t v = rows_[row];
        return v & kDiv ? kLetterKey | (v & ~kDiv) : hash64(s_->str(s_->artist(v).name)) >> 1;
    }
    int section_at(int row, int) const override
    {
        uint32_t v = rows_[row];
        return v & kDiv ? (int)(v & ~kDiv) : s_->artist(v).section;
    }
    bool item(int row, int, Kind& k, uint32_t& index) const override
    {
        if (row < 0 || row >= count() || (rows_[row] & kDiv))
            return false;
        k = Kind::Artist;
        index = rows_[row];
        return true;
    }
};

class SongModel : public Sectioned {
public:
    SongModel(std::shared_ptr<const Snapshot> s, const Player* p) : Sectioned(std::move(s)), player_(p)
    {
        int prev = -1;
        for (uint32_t i = 0; i < s_->tracks(); i++)
            push(s_->track(s_->song_order(i)).section, i, prev);
    }
    void fill(int row, Row& out) const override
    {
        uint32_t v = rows_[row];
        if (v & kDiv) {
            out.kind = Row::Divider;
            out.primary = section_letter((int)(v & ~kDiv));
            return;
        }
        const LibTrack& t = s_->track(s_->song_order(v));
        out.kind = Row::Item;
        out.number = std::to_string(v + 1);
        out.primary = s_->str(t.title);
        out.secondary = s_->str(t.artist);
        out.accent = player_ && player_->track() == s_->song_order(v);
    }
    uint64_t key(int row, int) const override
    {
        uint32_t v = rows_[row];
        return v & kDiv ? kLetterKey | (v & ~kDiv) : s_->track(s_->song_order(v)).id >> 1;
    }
    int section_at(int row, int) const override
    {
        uint32_t v = rows_[row];
        return v & kDiv ? (int)(v & ~kDiv) : s_->track(s_->song_order(v)).section;
    }
    bool item(int row, int, Kind& k, uint32_t& index) const override
    {
        if (row < 0 || row >= count() || (rows_[row] & kDiv))
            return false;
        k = Kind::Song;
        index = s_->song_order(rows_[row]);
        return true;
    }
    bool tracks(int row, int, std::vector<uint32_t>& out, uint32_t& start) const override
    {
        if (row < 0 || row >= count() || (rows_[row] & kDiv))
            return false;
        out.resize(s_->tracks());
        for (uint32_t i = 0; i < s_->tracks(); i++)
            out[i] = s_->song_order(i);
        start = rows_[row];
        return true;
    }

private:
    const Player* player_;
};

class AlbumModel : public SectionModel {
public:
    explicit AlbumModel(std::shared_ptr<const Snapshot> s) : s_(std::move(s))
    {
        std::fill(first_, first_ + kSectionCount, -1);
        int prev = -1;
        for (uint32_t i = 0; i < s_->albums(); i++) {
            uint32_t a = s_->album_order(i);
            int sec = s_->album(a).section;
            if (sec != prev) {
                if (first_[sec] < 0)
                    first_[sec] = (int)cells_.size();
                cells_.push_back(kDiv | (uint32_t)sec);
                prev = sec;
            }
            cells_.push_back(a);
        }
    }
    int count() const override { return ((int)cells_.size() + kCols - 1) / kCols; }
    int cells(int row) const override { return std::min(kCols, (int)cells_.size() - row * kCols); }
    void fill(int row, Row& out) const override
    {
        out.kind = Row::Grid;
        out.ncells = cells(row);
        for (int c = 0; c < out.ncells; c++) {
            uint32_t v = cells_[(size_t)row * kCols + c];
            Cell& cell = out.cells[c];
            cell.letter = (v & kDiv) != 0;
            if (cell.letter) {
                cell.title = section_letter((int)(v & ~kDiv));
                cell.sub.clear();
                cell.album = kNone;
            } else {
                const LibAlbum& a = s_->album(v);
                cell.title = s_->str(a.title);
                cell.sub = s_->str(a.artist);
                cell.album = v;
            }
        }
    }
    uint64_t key(int row, int col) const override
    {
        uint32_t v = cells_[(size_t)row * kCols + col];
        if (v & kDiv)
            return kLetterKey | (v & ~kDiv);
        const LibAlbum& a = s_->album(v);
        return hash64(std::string(s_->str(a.title)) + "\n" + s_->str(a.artist)) >> 1;
    }
    bool find(uint64_t key, int& row, int& col) const override
    {
        for (int r = 0; r < count(); r++)
            for (int c = 0; c < cells(r); c++)
                if (this->key(r, c) == key) {
                    row = r;
                    col = c;
                    return true;
                }
        return false;
    }
    bool has(int sec) const override { return sec >= 0 && sec < kSectionCount && first_[sec] >= 0; }
    int row_of(int sec) const override { return has(sec) ? first_[sec] / kCols : -1; }
    int col_of(int sec) const { return has(sec) ? first_[sec] % kCols : 0; }
    int section_at(int row, int col) const override
    {
        uint32_t v = cells_[(size_t)row * kCols + col];
        return v & kDiv ? (int)(v & ~kDiv) : s_->album(v).section;
    }
    bool is_letter(int row, int col) const override
    {
        size_t i = (size_t)row * kCols + col;
        return i < cells_.size() && (cells_[i] & kDiv);
    }
    bool item(int row, int col, Kind& k, uint32_t& index) const override
    {
        size_t i = (size_t)row * kCols + col;
        if (row < 0 || col < 0 || i >= cells_.size() || (cells_[i] & kDiv))
            return false;
        k = Kind::Album;
        index = cells_[i];
        return true;
    }
    bool tracks(int row, int col, std::vector<uint32_t>& out, uint32_t& start) const override
    {
        size_t i = (size_t)row * kCols + col;
        if (row < 0 || col < 0 || i >= cells_.size() || (cells_[i] & kDiv))
            return false;
        const LibAlbum& a = s_->album(cells_[i]);
        out.clear();
        for (uint32_t k = 0; k < a.count; k++)
            out.push_back(s_->album_track(a.first + k));
        start = 0;
        return !out.empty();
    }

private:
    static constexpr int kCols = 3;
    std::shared_ptr<const Snapshot> s_;
    std::vector<uint32_t> cells_;
    int first_[kSectionCount];
};

class GenreModel : public Sectioned {
public:
    explicit GenreModel(std::shared_ptr<const Snapshot> s) : Sectioned(std::move(s)), genres_(genres(*s_))
    {
        int prev = -1;
        for (uint32_t i = 0; i < genres_.size(); i++)
            push(genres_[i].section, i, prev);
    }
    void fill(int row, Row& out) const override
    {
        uint32_t v = rows_[row];
        if (v & kDiv) {
            out.kind = Row::Divider;
            out.primary = section_letter((int)(v & ~kDiv));
            return;
        }
        out.kind = Row::Item;
        out.bold = true;
        out.primary = s_->str(genres_[v].name);
        out.secondary = count_label(genres_[v].count, "song", "songs");
    }
    uint64_t key(int row, int) const override
    {
        uint32_t v = rows_[row];
        return v & kDiv ? kLetterKey | (v & ~kDiv) : hash64(s_->str(genres_[v].name)) >> 1;
    }
    int section_at(int row, int) const override
    {
        uint32_t v = rows_[row];
        return v & kDiv ? (int)(v & ~kDiv) : genres_[v].section;
    }
    bool tracks(int row, int, std::vector<uint32_t>& out, uint32_t& start) const override
    {
        if (row < 0 || row >= count() || (rows_[row] & kDiv))
            return false;
        out = genre_tracks(*s_, genres_[rows_[row]].name);
        start = 0;
        return !out.empty();
    }

private:
    std::vector<Genre> genres_;
};

class ListsModel : public SectionModel {
public:
    PlaylistRows rows;
    int count() const override { return rows.count(); }
    void fill(int row, Row& out) const override { rows.fill(row, out); }
    uint64_t key(int row, int col) const override { return rows.key(row, col); }
    bool find(uint64_t key, int& row, int& col) const override { return rows.find(key, row, col); }
    bool has(int) const override { return false; }
    int row_of(int) const override { return -1; }
    int section_at(int, int) const override { return 0; }
    bool is_letter(int, int) const override { return false; }
    bool tracks(int row, int, std::vector<uint32_t>& out, uint32_t& start) const override
    {
        const Playlist* p = rows.list(row);
        if (!p)
            return false;
        out = p->tracks;
        start = 0;
        return !out.empty();
    }
};

class FolderModel : public SectionModel {
public:
    FolderModel(std::shared_ptr<const Snapshot> s, std::shared_ptr<const Folders> f, uint32_t d, const Player* p)
        : s_(std::move(s)), f_(std::move(f)), d_(d), player_(p)
    {
    }
    int lead() const { return f_ && d_ ? 1 : 0; }
    int count() const override { return f_ ? lead() + (int)(f_->dir(d_).children + f_->dir(d_).own) : 0; }
    bool label(int row) const { return row == 0 && lead(); }
    uint32_t folder_at(int row) const
    {
        row -= lead();
        return f_ && row >= 0 && (uint32_t)row < f_->dir(d_).children ? f_->dir(d_).child + (uint32_t)row : kNone;
    }
    uint32_t song_at(int row) const { return (uint32_t)(row - lead()) - f_->dir(d_).children; }
    void fill(int row, Row& out) const override
    {
        if (label(row)) {
            out.kind = Row::Label;
            out.primary.clear();
            for (uint32_t x = d_; x; x = f_->dir(x).parent)
                out.primary = std::string(f_->name(x)) + (out.primary.empty() ? "" : " / " + out.primary);
            return;
        }
        uint32_t d = folder_at(row);
        out.kind = Row::Item;
        if (d != kNone) {
            out.bold = true;
            out.primary = f_->name(d);
            out.secondary = count_label(f_->dir(d).total, "song", "songs");
            return;
        }
        uint32_t k = song_at(row);
        uint32_t i = f_->own_track(d_, k);
        const LibTrack& t = s_->track(i);
        out.number = std::to_string(k + 1);
        out.primary = s_->str(t.title);
        out.secondary = s_->str(t.artist);
        out.accent = player_ && player_->track() == i;
    }
    uint64_t key(int row, int) const override
    {
        if (label(row))
            return kLetterKey;
        uint32_t d = folder_at(row);
        if (d != kNone)
            return kLetterKey | (hash64(f_->name(d)) >> 2 | 1);
        return s_->track(f_->own_track(d_, song_at(row))).id >> 1;
    }
    bool find(uint64_t key, int& row, int& col) const override
    {
        for (int r = 0; r < count(); r++)
            if (this->key(r, 0) == key) {
                row = r;
                col = 0;
                return true;
            }
        return false;
    }
    bool has(int) const override { return false; }
    int row_of(int) const override { return -1; }
    int section_at(int, int) const override { return 0; }
    bool is_letter(int, int) const override { return false; }
    bool item(int row, int, Kind& k, uint32_t& index) const override
    {
        if (row < 0 || row >= count() || label(row) || folder_at(row) != kNone)
            return false;
        k = Kind::Song;
        index = f_->own_track(d_, song_at(row));
        return true;
    }
    bool tracks(int row, int, std::vector<uint32_t>& out, uint32_t& start) const override
    {
        if (row < 0 || row >= count() || label(row))
            return false;
        uint32_t d = folder_at(row);
        out = f_->tracks(d != kNone ? d : d_);
        start = d != kNone ? 0 : f_->dir(d_).total - f_->dir(d_).own + song_at(row);
        return !out.empty();
    }

private:
    std::shared_ptr<const Snapshot> s_;
    std::shared_ptr<const Folders> f_;
    uint32_t d_;
    const Player* player_;
};

}

Hub::Hub(Fonts& f, TileCache& t, GlyphCache& g) : fonts_(f), tiles_(t), glyphs_(g) {}

Hub::~Hub() = default;

void Hub::start()
{
    chrome_.measure(fonts_, "music", std::vector<const char*>(kPivotNames, kPivotNames + kPivots));
    chrome_.set_active(pivot_);
    if (!snap_)
        set_library(Snapshot::empty(), 0);
}

void Hub::set_library(std::shared_ptr<const Snapshot> s, int64_t now, std::shared_ptr<const Folders> f)
{
    snap_ = std::move(s);
    if (f && f->stamp() != snap_->head().paths_stamp)
        f.reset();
    std::string at = folders_ ? folders_->path(folder_) : "";
    folders_ = std::move(f);
    folder_ = 0;
    int land = -1;
    std::string gone;
    while (folders_ && (folder_ = folders_->find(at)) == kNone) {
        size_t slash = at.rfind('/');
        gone = at.substr(slash == std::string::npos ? 0 : slash + 1);
        at = slash == std::string::npos ? "" : at.substr(0, slash);
    }
    if (folder_ == kNone)
        folder_ = 0;
    if (folders_ && !gone.empty()) {
        const FolderDir& p = folders_->dir(folder_);
        uint32_t k = 0;
        while (k < p.children && folder_less(folders_->name(p.child + k), gone.c_str()))
            k++;
        land = (int)std::min(k, p.children ? p.children - 1 : 0);
    }
    std::unique_ptr<SectionModel> next[kPivots];
    next[0] = std::make_unique<ArtistModel>(snap_);
    next[1] = std::make_unique<AlbumModel>(snap_);
    next[kSongPivot] = std::make_unique<SongModel>(snap_, playing_);
    next[kGenrePivot] = std::make_unique<GenreModel>(snap_);
    auto lists = std::make_unique<ListsModel>();
    lists->rows.set = lists_;
    lists->rows.player = player_;
    lists->rows.favs = favs_;
    next[kListPivot] = std::move(lists);
    next[kFolderPivot] = std::make_unique<FolderModel>(snap_, folders_, folder_, playing_);
    for (int i = 0; i < kPivots; i++) {
        bool grid = i == 1;
        if (!models_[i]) {
            panes_[i].attach(next[i].get(), grid ? tok::tileRowPitch : tok::rowHeight, tok::contentTop, tok::canvasH);
            if (grid) {
                panes_[i].cell_h = tok::tileCellH;
                panes_[i].cell_x = {tok::hubEdge, tok::hubEdge + tok::tileS + tok::gutter,
                                    tok::hubEdge + 2 * (tok::tileS + tok::gutter)};
            }
        } else {
            panes_[i].reset_model(next[i].get(), now);
        }
        models_[i] = std::move(next[i]);
    }
    if (land >= 0)
        show_folder(folder_, land, now);
    dirty_ = true;
}

bool Hub::on_folder() const
{
    return pivot_ == kFolderPivot &&
           static_cast<const FolderModel*>(models_[kFolderPivot].get())->folder_at(panes_[kFolderPivot].focus_row()) != kNone;
}

void Hub::show_folder(uint32_t d, int row, int64_t now)
{
    folder_ = d;
    auto m = std::make_unique<FolderModel>(snap_, folders_, d, playing_);
    ListView& pane = panes_[kFolderPivot];
    pane.reset_model(m.get(), now, 0);
    row += m->lead();
    models_[kFolderPivot] = std::move(m);
    pane.set_focus(row, 0, now, false);
    pane.scroll().set(std::max<pos64>(0, (pos64)(pane.focus_row() + 1) * pane.pitch() - (pane.bottom() - pane.top())));
    dirty_ = true;
}

bool Hub::skip_label(int64_t now)
{
    ListView& pane = panes_[kFolderPivot];
    auto* m = static_cast<const FolderModel*>(models_[kFolderPivot].get());
    if (!m || !m->label(pane.focus_row()) || m->count() < 2)
        return false;
    pane.set_focus(1, 0, now, false);
    return true;
}

bool Hub::enter(int64_t now)
{
    if (!on_folder() || scan_shown())
        return false;
    auto* m = static_cast<const FolderModel*>(models_[kFolderPivot].get());
    show_folder(m->folder_at(panes_[kFolderPivot].focus_row()), 0, now);
    return true;
}

bool Hub::up(int64_t now)
{
    if (pivot_ != kFolderPivot || !folders_ || folder_ == 0 || scan_shown())
        return false;
    if (motion_.active(now))
        return true;
    uint32_t from = folder_, to = folders_->dir(from).parent;
    show_folder(to, (int)(from - folders_->dir(to).child), now);
    return true;
}

void Hub::set_playlists(std::shared_ptr<const PlaylistSet> p, int64_t now)
{
    lists_ = std::move(p);
    auto* m = static_cast<ListsModel*>(models_[kListPivot].get());
    if (!m)
        return;
    m->rows.replace(panes_[kListPivot], m, lists_, now);
    if (pivot_ == kListPivot)
        dirty_ = true;
}

void Hub::set_favorites(const Favorites* f, int64_t now)
{
    favs_ = f;
    fav_rev_ = f ? f->rev() : 0;
    auto* m = static_cast<ListsModel*>(models_[kListPivot].get());
    if (!m)
        return;
    uint64_t key = panes_[kListPivot].focus_key();
    m->rows.favs = f;
    panes_[kListPivot].reset_model(m, now, key);
    if (pivot_ == kListPivot)
        dirty_ = true;
}

bool Hub::lists_stale(const Player* pl) const
{
    return pl != player_ || (pl && pl->slots() != slots_) || (favs_ && favs_->rev() != fav_rev_);
}

void Hub::sync_lists(const Player* pl)
{
    player_ = pl;
    slots_ = pl ? pl->slots() : 0;
    fav_rev_ = favs_ ? favs_->rev() : 0;
    auto* m = static_cast<ListsModel*>(models_[kListPivot].get());
    if (!m)
        return;
    m->rows.player = pl;
    panes_[kListPivot].invalidate();
    if (pivot_ == kListPivot)
        dirty_ = true;
}

void Hub::playing_changed()
{
    panes_[kSongPivot].invalidate();
    panes_[kFolderPivot].invalidate();
    if (pivot_ == kSongPivot || pivot_ == kFolderPivot)
        dirty_ = true;
}

void Hub::set_pivot(int p)
{
    p = std::clamp(p, 0, kPivots - 1);
    if (p == pivot_)
        return;
    motion_.end();
    pivot_ = p;
    chrome_.set_active(p);
    dirty_ = true;
}

void Hub::open_first(int64_t now)
{
    set_pivot(0);
    panes_[0].set_focus(0, 0, now, false);
    panes_[0].scroll().set(0);
    dirty_ = true;
}

void Hub::draw_text(Canvas& c, const TextStyle& st, const std::string& s, int x64, int base, int a, Rect clip)
{
    if (!draw_clipped(c, fonts_, st, s, x64, base, a, clip))
        retry_ = true;
}

void Hub::draw_grid_row(Canvas& c, const Row& r, int top, int row, bool hide_focus)
{
    const ListView& pane = panes_[pivot_];
    int tile = px(tok::tileS);
    TextStyle cs = role::gridCaption.style();
    for (int i = 0; i < r.ncells; i++) {
        const Cell& cell = r.cells[i];
        int x = px(pane.cell_x[i]);
        bool focused = !hide_focus && row == pane.focus_row() && i == pane.focus_col();
        Rect t{x, top, x + tile, top + tile};
        if (cell.letter) {
            int bw = px(focused ? tok::letterTileBorderFocused : tok::letterTileBorder);
            int ba = alpha256(focused ? tok::alpha_full : tok::letterTileBorderAlpha);
            c.fill(t, tok::color_bg);
            c.blend({t.x0, t.y0, t.x1, t.y0 + bw}, kWhite, ba);
            c.blend({t.x0, t.y1 - bw, t.x1, t.y1}, kWhite, ba);
            c.blend({t.x0, t.y0 + bw, t.x0 + bw, t.y1 - bw}, kWhite, ba);
            c.blend({t.x1 - bw, t.y0 + bw, t.x1, t.y1 - bw}, kWhite, ba);
            TextStyle ls = role::letterGlyph.style();
            int w = fonts_.width64(ls, cell.title.c_str());
            draw_text(c, ls, cell.title, (x + tile - px(tok::letterInsetX)) * 64 - w, top + tile - px(tok::letterInsetBaseline),
                      alpha256(role::letterGlyph.alpha), t);
            continue;
        }
        const Image* img = cell.album != kNone ? tiles_.get(cell.album, tile) : nullptr;
        if (img && img->w == tile)
            c.blit(*img, x, top);
        else
            c.fill(t, tok::color_tile);
        if (focused) {
            int b = px(tok::focus_border);
            c.fill({x - b, top - b, x + tile + b, top}, kWhite);
            c.fill({x - b, top + tile, x + tile + b, top + tile + b}, kWhite);
            c.fill({x - b, top, x, top + tile}, kWhite);
            c.fill({x + tile, top, x + tile + b, top + tile}, kWhite);
        }
        Rect cap{x, top + tile, x + tile, top + tile + px(tok::tileCaptionBand)};
        int ta = alpha256(focused ? tok::alpha_full : role::gridCaption.alpha);
        draw_text(c, cs, cell.title, x * 64, top + tile + px(tok::tileCaptionDrop), ta, cap);
        draw_text(c, cs, cell.sub, x * 64, top + tile + px(tok::tileCaptionDrop + tok::tileCaptionPitch),
                  alpha256(role::gridCaption.alpha), cap);
    }
}

bool Hub::scan_shown() const { return scanning_ && snap_ && snap_->tracks() == 0; }

void Hub::set_scan(bool scanning, int found)
{
    if (scanning != scanning_)
        dirty_ = true;
    scanning_ = scanning;
    found_ = found;
}

bool Hub::scan_stale(int64_t now) const
{
    return scan_shown() && found_ != found_drawn_ && now - scan_at_ >= (tok::motion_progress >> kFxBits);
}

int64_t Hub::scan_wake() const
{
    return scan_shown() && found_ != found_drawn_ ? scan_at_ + (tok::motion_progress >> kFxBits) : -1;
}

void Hub::draw_content(Canvas& c, int64_t now, bool hide_focus)
{
    Rect area{0, px(tok::contentTop), kPortraitW, kPortraitH};
    Rect edge{0, area.y0 - px(tok::focus_border), kPortraitW, kPortraitH};
    Rect keep = c.clip();
    c.set_clip(edge.intersect(keep));
    c.vgradient(edge, tok::color_bg, accent(), alpha256(tok::pageSurface_alphaTop), 0, 0, kPortraitH);
    c.set_clip(area.intersect(keep));
    if (scan_shown()) {
        Row r;
        r.bold = true;
        r.primary = "scanning";
        r.secondary = count_label((uint32_t)found_, "song", "songs");
        if (!draw_list_row(c, fonts_, nullptr, r, px(tok::contentTop), tok::type_listPlaylist_alpha))
            retry_ = true;
        found_drawn_ = found_;
        scan_at_ = now;
    }
    ListView& pane = panes_[pivot_];
    int n = pane.model() && !scan_shown() ? pane.model()->count() : 0;
    if (n > 0) {
        int first = pane.first_visible(), last = pane.last_visible();
        bool grid = pivot_ == 1;
        if (!grid && !hide_focus) {
            pos64 bar = (pos64)tok::contentTop + pane.bar_top(now) - pane.offset();
            int by = px64(bar);
            c.fill({px(tok::hubEdge - tok::focus_barOffset), by, px(tok::hubEdge - tok::focus_barOffset + tok::focus_barWidth),
                    by + px(tok::rowHeight)},
                   kWhite);
        }
        for (int r = first; r <= last; r++) {
            pos64 top = (pos64)tok::contentTop + (pos64)r * pane.pitch() - pane.offset();
            Row& row = pane.slot(r);
            if (grid) {
                c.set_clip((px64(top) >= area.y0 ? edge : area).intersect(keep));
                draw_grid_row(c, row, px64(top), r, hide_focus);
                c.set_clip(area.intersect(keep));
            } else if (row.kind == Row::Label)
                draw_text(c, role::sectionLabel.style(),
                          fit_path(row.primary, to64(tok::canvasW - tok::hubEdge) - to64(tok::hubEdge),
                                   "...",
                                   [&](const std::string& s) { return fonts_.width64(role::sectionLabel.style(), s.c_str()); }),
                          to64(tok::hubEdge),
                          px64(top) + px(tok::rowHeight) - px(tok::settingsLabelBaselineInset),
                          alpha256(role::sectionLabel.alpha), {0, px64(top), px(tok::canvasW - tok::hubEdge), px64(top + tok::rowHeight)});
            else if (!draw_list_row(c, fonts_, &glyphs_, row, px64(top),
                                    row.bold ? pane.row_alpha(r, now, tok::type_listPlaylist_alpha, tok::type_listPlaylist_alphaDim)
                                             : pane.row_alpha(r, now, tok::type_listPrimary_alpha, tok::type_listPrimary_alphaDim),
                                    !hide_focus && r == pane.focus_row()))
                retry_ = true;
        }
    }
    c.set_clip(keep);
}

void Hub::switch_pivot(int p, int64_t now)
{
    p = std::clamp(p, 0, kPivots - 1);
    if (p == pivot_)
        return;
    if (!scratch_.px) {
        set_pivot(p);
        return;
    }
    land();
    Canvas sc(scratch_);
    Rect area{0, px(tok::contentTop), kPortraitW, kPortraitH};
    sc.set_clip(area);
    fonts_.begin_frame(-1);
    draw_content(sc, now, false);
    fonts_.begin_frame(kGlyphCap);
    from_pivot_ = pivot_;
    int dir = p > pivot_ ? 1 : -1;
    pivot_ = p;
    chrome_.switch_to(p, now);
    motion_.begin(now, dir);
    dirty_ = true;
}

void Hub::land()
{
    motion_.end();
    chrome_.land();
    dirty_ = true;
}

void Hub::draw_motion(Canvas& c, int64_t now)
{
    Rect area{0, px(tok::contentTop), kPortraitW, kPortraitH};
    if (motion_.needs_in(now)) {
        Canvas sc(scratch_);
        sc.set_clip(area);
        bool keep = retry_;
        retry_ = false;
        fonts_.begin_frame(-1);
        draw_content(sc, now, false);
        fonts_.begin_frame(kGlyphCap);
        if (!retry_)
            motion_.set_in_ready();
        retry_ = keep || retry_;
    }
    Rect keep = c.clip();
    c.set_clip(area.intersect(keep));
    c.vgradient(area, tok::color_bg, accent(), alpha256(tok::pageSurface_alphaTop), 0, 0, kPortraitH);
    const ListView& pane = panes_[motion_.entering(now) ? pivot_ : from_pivot_];
    if (pane.model() && pane.model()->count())
        motion_.compose(scratch_, c, area, tok::contentTop, pane.pitch(), pane.offset(), pane.first_visible(),
                        pane.last_visible(), now);
    c.set_clip(keep);
}

void Hub::render(Canvas& c, int64_t now, fx fly, bool hide_focus)
{
    retry_ = false;
    Rect band = fly ? Rect{0, 0, kPortraitW, px(tok::pivotBottom)} : kScreen;
    c.set_clip(band);
    c.vgradient(band, tok::color_bg, accent(), alpha256(tok::pageSurface_alphaTop), 0, 0, kPortraitH);
    if (!chrome_.draw(c, fonts_, fly, now))
        retry_ = true;
    c.set_clip(kScreen);
    bool moving = !fly && (motion_.active(now) || chrome_.moving(now));
    if (!fly) {
        if (motion_.active(now))
            draw_motion(c, now);
        else
            draw_content(c, now, hide_focus);
        drawn_off_ = panes_[pivot_].offset();
    }
    drawn_at_ = now;
    dirty_ = retry_ || moving;
}

Rect Hub::update(Canvas& c, int64_t now)
{
    ListView& pane = panes_[pivot_];
    bool content = pane.animating(now) || pane.animating(drawn_at_) || retry_ || pane.offset() != drawn_off_ ||
                   scan_stale(now);
    if (dirty_) {
        render(c, now, 0, false);
        return kScreen;
    }
    if (!content)
        return {};
    retry_ = false;
    draw_content(c, now, false);
    drawn_at_ = now;
    drawn_off_ = pane.offset();
    return {0, px(tok::contentTop) - px(tok::focus_border), kPortraitW, kPortraitH};
}

bool Hub::step(int64_t now)
{
    bool moved = panes_[pivot_].step(now);
    if (pivot_ == kFolderPivot)
        skip_label(now);
    return moved;
}

bool Hub::animating(int64_t now) const
{
    const ListView& pane = panes_[pivot_];
    return dirty_ || retry_ || motion_.active(now) || chrome_.moving(now) || pane.animating(now) || pane.animating(drawn_at_) || pane.dragging();
}

bool Hub::idle(int64_t now) const
{
    const ListView& pane = panes_[pivot_];
    return !pane.moving() && !pane.animating(now) && !pane.pressed() && !touch_content_ && !motion_.active(now) &&
           !chrome_.moving(now);
}

void Hub::sections(bool avail[kSectionCount]) const
{
    for (int i = 0; i < kSectionCount; i++)
        avail[i] = models_[pivot_] && models_[pivot_]->has(i);
}

int Hub::focus_section() const
{
    const ListView& pane = panes_[pivot_];
    const SectionModel* m = models_[pivot_].get();
    if (!m || m->count() == 0)
        return -1;
    return m->section_at(pane.focus_row(), pane.focus_col());
}

bool Hub::selection(std::vector<uint32_t>& tracks, uint32_t& start) const
{
    const ListView& pane = panes_[pivot_];
    const SectionModel* m = models_[pivot_].get();
    return m && m->count() && m->tracks(pane.focus_row(), pane.focus_col(), tracks, start);
}

const Playlist* Hub::focused_list() const
{
    auto* m = static_cast<const ListsModel*>(models_[kListPivot].get());
    return pivot_ == kListPivot && m ? m->rows.list(panes_[kListPivot].focus_row()) : nullptr;
}

bool Hub::pressed_item() const
{
    const ListView& pane = panes_[pivot_];
    const SectionModel* m = models_[pivot_].get();
    return touch_content_ && !scan_shown() && pane.pressed_row() >= 0 && !on_label(pane.pressed_row()) && m &&
           !m->is_letter(pane.focus_row(), pane.focus_col());
}

bool Hub::on_label(int row) const
{
    return pivot_ == kFolderPivot && static_cast<const FolderModel*>(models_[kFolderPivot].get())->label(row);
}

bool Hub::target(Kind& k, uint32_t& index) const
{
    const ListView& pane = panes_[pivot_];
    const SectionModel* m = models_[pivot_].get();
    return m && m->count() && m->item(pane.focus_row(), pane.focus_col(), k, index);
}

void Hub::jump(int section, int64_t now)
{
    SectionModel* m = models_[pivot_].get();
    ListView& pane = panes_[pivot_];
    int row = m ? m->row_of(section) : -1;
    if (row < 0)
        return;
    int col = 0;
    if (pivot_ == 1)
        col = static_cast<AlbumModel*>(m)->col_of(section);
    pane.set_focus(row, col, now, false);
    pane.scroll().set((pos64)row * pane.pitch());
    dirty_ = true;
}

Hub::Act Hub::event(const Event& e, int64_t now)
{
    if (motion_.active(now)) {
        touch_content_ = false;
        touch_x_ = touch_y_ = INT32_MIN / 2;
        return Act::None;
    }
    ListView& pane = panes_[pivot_];
    const SectionModel* m = scan_shown() ? nullptr : models_[pivot_].get();
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        pane.move(e.kind == Ev::KnobCw ? 1 : -1, now);
        if (pivot_ == kFolderPivot && skip_label(now))
            pane.scroll().animate(now, 0, tok::motion_scroll >> kFxBits, Curve::EaseIn);
        return Act::None;
    case Ev::KnobSelect:
        if (m && m->count() && m->is_letter(pane.focus_row(), pane.focus_col()))
            return Act::Jump;
        return m && m->count() ? Act::Select : Act::None;
    case Ev::TouchDown:
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_content_ = e.y >= tok::contentTop;
        if (touch_content_) {
            int was = pane.focus_row();
            pane.press(e.x, e.y, now);
            if (on_label(pane.pressed_row()))
                pane.set_focus(was, 0, now, false);
        }
        return Act::None;
    case Ev::TouchMove:
        if (touch_content_)
            pane.move_touch(e.x, e.y, now);
        return Act::None;
    case Ev::TouchUp: {
        if (touch_content_) {
            touch_content_ = false;
            int r = -1, c = 0;
            if (on_label(pane.pressed_row())) {
                pane.cancel();
                return Act::None;
            }
            if (!pane.release(e.x, e.y, now, r, c) || !m)
                return Act::None;
            return m->is_letter(r, c) ? Act::Jump : Act::Select;
        }
        int64_t dx = e.x - touch_x_, dy = e.y - touch_y_;
        int64_t slop = tok::touchSlop;
        if (dx * dx + dy * dy > slop * slop)
            return Act::None;
        int pv = chrome_.pivot_hit(touch_x_, touch_y_);
        if (pv >= 0) {
            switch_pivot(pv, now);
            return Act::None;
        }
        if (chrome_.header_hit(touch_x_, touch_y_))
            return Act::Back;
        return Act::None;
    }
    default:
        return Act::None;
    }
}

}
