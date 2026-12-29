#include "hub.h"

#include <algorithm>
#include <cstdlib>
#include <unordered_map>

#include "../core/log.h"
#include "../gfx/shape.h"
#include "../lib/library.h"
#include "../lib/util.h"
#include "accent.h"
#include "overlay.h"
#include "pages.h"
#include "prefs.h"
#include "size.h"

namespace fd {

namespace {

using HubRow = SectionRow;
using RowTable = std::shared_ptr<const SectionRows>;
constexpr uint64_t kLetterKey = 1ull << 63;
constexpr uint64_t kQueryKey = kLetterKey | (1ull << 62);
constexpr uint64_t kLabelKey = kQueryKey | 1;
constexpr uint64_t kFolderKey = kLetterKey | (1ull << 61);
constexpr GridLay kGrid = grid_lay();
static_assert(kGridTile == kGrid.tile, "the albums grid thumbnail is the drawn tile");
constexpr int kBandRank = 1 << 20;

const char* kPivotNames[kPivots] = {"albums", "artists", "playlists", "songs", "genres", "folders"};
const char* kSearchNames[kSearchPivots] = {"artists", "albums", "songs"};
const char* kSearchPanes[2][kSearchPivots] = {{"searchhits artists", "searchhits albums", "searchhits songs"},
                                              {"search artists", "search albums", "search songs"}};
const char* kBookNames[kBookPivots] = {"books"};

int to64(fx u) { return (to_px(u) + 512) >> 10; }

Role caption_role() { return role::gridCaption; }

const Role& letter_role() { return role::letterGlyph; }

void warm_grid_row(const Row& r, TileCache& tiles, std::vector<WarmText>& out)
{
    Scope scope(Fit::Std, "hub.grid");
    for (int i = 0; i < r.ncells; i++) {
        const Cell& cell = r.cells[i];
        if (cell.letter) {
            warm_add(out, letter_role().style(), cell.title);
        } else {
            TextStyle cs = caption_role().style();
            warm_add(out, cs, cell.title);
            if (cell.accent && accent_bold(cs))
                warm_add(out, cs, cell.title);
            warm_add(out, caption_role().style(), cell.sub);
            if (cell.album != kNone && !cell.title.empty() &&
                tiles.album_cover(cell.album, std_px(kGrid.tile)) != CoverTile::Ready)
                out.push_back({role::boxCaptionLib.style(), cell.title, 0, Dir::Auto, true});
        }
    }
}

}

std::string count_label(uint32_t n, const char* one, const char* many)
{
    return std::to_string(n) + " " + (n == 1 ? one : many);
}

void warm_view(ListView& v, TileCache& tiles, int r0, int r1, std::vector<WarmText>& out)
{
    int n = v.model() && v.pitch() > 0 ? v.model()->count() : 0;
    for (int r = std::max(r0, v.box_row ? 1 : 0); r < n && r <= r1; r++) {
        Row row;
        v.model()->fill(r, row);
        if (row.ncells)
            warm_grid_row(row, tiles, out);
        else
            warm_list_row(row, out);
    }
}

namespace {

class Sectioned : public SectionModel {
public:
    Sectioned(std::shared_ptr<const Snapshot> s, RowTable t)
        : s_(std::move(s)), table_(std::move(t)), rows_(table_->rows), first_(table_->first)
    {
    }
    int count() const override { return (int)rows_.size(); }
    bool has(int sec) const override { return sec >= 0 && sec < kSectionCount && first_[sec] >= 0; }
    int row_of(int sec) const override { return has(sec) ? first_[sec] : -1; }
    bool is_letter(int row, int) const override { return row >= 0 && row < count() && rows_[row].div; }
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
    std::shared_ptr<const Snapshot> s_;
    RowTable table_;
    const std::vector<HubRow>& rows_;
    const int* first_;
};

class ArtistModel : public Sectioned {
public:
    ArtistModel(std::shared_ptr<const Snapshot> s, const Playing* np, std::shared_ptr<const AlbumArtistList> l,
                RowTable t)
        : Sectioned(std::move(s), std::move(t)), lit_(np), list_(std::move(l))
    {
    }
    static RowTable hits(const Snapshot& s, const SearchHits& h)
    {
        auto r = std::make_shared<SectionRows>();
        for (uint32_t a : h.artists)
            r->push(s.artist(a).section, a);
        return r;
    }
    void fill(int row, Row& out) const override
    {
        if (row < 0 || row >= count())
            return;
        HubRow h = rows_[row];
        uint32_t v = h.v;
        out.collection = true;
        if (h.div) {
            out.kind = Row::Divider;
            out.primary = section_letter((int)v);
            return;
        }
        out.kind = Row::Item;
        out.primary = artist_name(*s_, v);
        out.accent = lit_ && lit_->artist(v);
        out.ring = true;
        out.thumbs = &albums_of(v);
    }
    bool collection() const override { return true; }
    bool tracks(int row, int, std::vector<uint32_t>& out, uint32_t& start) const override
    {
        if (row < 0 || row >= count() || rows_[row].div)
            return false;
        std::vector<uint32_t> t = artist_songs(*s_, list_.get(), rows_[row].v);
        out.insert(out.end(), t.begin(), t.end());
        start = 0;
        return !out.empty();
    }
    uint64_t key(int row, int) const override
    {
        HubRow h = rows_[row];
        uint32_t v = h.v;
        return h.div ? kLetterKey | v : hash64(artist_name(*s_, v)) >> 1;
    }
    int section_at(int row, int) const override
    {
        HubRow h = rows_[row];
        uint32_t v = h.v;
        return h.div ? (int)v : section(v);
    }
    bool item(int row, int, Kind& k, uint32_t& index) const override
    {
        if (row < 0 || row >= count() || rows_[row].div)
            return false;
        k = Kind::Artist;
        index = rows_[row].v;
        return true;
    }

private:
    int section(uint32_t v) const { return v == kVariousRow ? list_->various_section : s_->artist(v).section; }
    const std::vector<uint32_t>& albums_of(uint32_t v) const
    {
        auto it = albums_.find(v);
        if (it == albums_.end())
            it = albums_.emplace(v, artist_albums(*s_, list_.get(), v)).first;
        return it->second;
    }

    const Playing* lit_;
    std::shared_ptr<const AlbumArtistList> list_;
    mutable std::unordered_map<uint32_t, std::vector<uint32_t>> albums_;
};

class SongModel : public Sectioned {
public:
    SongModel(std::shared_ptr<const Snapshot> s, const Player* p, RowTable t,
              std::shared_ptr<const SearchHits> h = nullptr)
        : Sectioned(std::move(s), std::move(t)), player_(p), hits_(std::move(h))
    {
    }
    static RowTable hits(const Snapshot& s, const SearchHits& h)
    {
        auto r = std::make_shared<SectionRows>();
        for (uint32_t i = 0; i < h.songs.size(); i++)
            r->push(s.track(h.songs[i]).section, i);
        return r;
    }
    void fill(int row, Row& out) const override
    {
        if (row < 0 || row >= count())
            return;
        HubRow h = rows_[row];
        uint32_t v = h.v;
        out.song = true;
        if (h.div) {
            out.kind = Row::Divider;
            out.primary = section_letter((int)v);
            return;
        }
        const LibTrack& t = s_->track(at(v));
        out.kind = Row::Item;
        out.primary = s_->str(t.title);
        out.secondary = s_->str(t.artist);
        if (t.album < s_->albums())
            out.album = s_->str(s_->album(t.album).title);
        out.accent = player_ && player_->track() == at(v);
    }
    bool song() const override { return true; }
    uint64_t key(int row, int) const override
    {
        HubRow h = rows_[row];
        uint32_t v = h.v;
        return h.div ? kLetterKey | v : s_->track(at(v)).id >> 1;
    }
    int section_at(int row, int) const override
    {
        HubRow h = rows_[row];
        uint32_t v = h.v;
        return h.div ? (int)v : s_->track(at(v)).section;
    }
    bool item(int row, int, Kind& k, uint32_t& index) const override
    {
        if (row < 0 || row >= count() || rows_[row].div)
            return false;
        k = Kind::Song;
        index = at(rows_[row].v);
        return true;
    }
    bool tracks(int row, int, std::vector<uint32_t>& out, uint32_t& start) const override
    {
        if (row < 0 || row >= count() || rows_[row].div)
            return false;
        if (hits_) {
            out = hits_->songs;
        } else {
            out.resize(s_->music_tracks());
            for (uint32_t i = 0; i < s_->music_tracks(); i++)
                out[i] = s_->song_order(i);
        }
        start = rows_[row].v;
        return true;
    }

private:
    uint32_t at(uint32_t v) const { return hits_ ? hits_->songs[v] : s_->song_order(v); }

    const Player* player_;
    std::shared_ptr<const SearchHits> hits_;
};

class AlbumModel : public SectionModel {
public:
    AlbumModel(std::shared_ptr<const Snapshot> s, const Playing* np, RowTable t,
               std::shared_ptr<const BookGrid> books = nullptr)
        : s_(std::move(s)), books_(std::move(books)), lit_(np), table_(std::move(t)), cells_(table_->rows),
          first_(table_->first)
    {
    }
    static RowTable hits(const Snapshot& s, const SearchHits& h)
    {
        auto r = std::make_shared<SectionRows>();
        for (uint32_t a : h.albums)
            r->push(s.album(a).section, a);
        return r;
    }
    static RowTable books(const Snapshot& s, const BookGrid& g)
    {
        auto r = std::make_shared<SectionRows>();
        for (uint32_t a : g.ids) {
            const ShelfBook* b = g.shelf ? g.shelf->of(a) : nullptr;
            r->push(b ? b->section : s.album(a).section, a);
        }
        return r;
    }
    int count() const override { return ((int)cells_.size() + kCols - 1) / kCols; }
    int cells(int row) const override { return std::min(kCols, (int)cells_.size() - row * kCols); }
    void fill(int row, Row& out) const override
    {
        if (row < 0 || row >= count())
            return;
        out.kind = Row::Grid;
        out.ncells = cells(row);
        for (int c = 0; c < out.ncells; c++) {
            HubRow h = cells_[(size_t)row * kCols + c];
            uint32_t v = h.v;
            Cell& cell = out.cells[c];
            cell.letter = h.div;
            if (cell.letter) {
                cell.title = section_letter((int)v);
                cell.sub.clear();
                cell.album = kNone;
                cell.accent = false;
            } else if (const ShelfBook* b = epub(v)) {
                cell.title = b->title;
                cell.sub = shelf_sub(*b);
                cell.album = v;
                cell.accent = false;
            } else {
                const LibAlbum& a = s_->album(v);
                cell.title = s_->str(a.title);
                cell.sub = s_->str(a.artist);
                cell.album = v;
                cell.accent = lit_ && lit_->album(v);
            }
        }
    }
    uint64_t key(int row, int col) const override
    {
        HubRow h = cells_[(size_t)row * kCols + col];
        uint32_t v = h.v;
        if (h.div)
            return kLetterKey | v;
        const ShelfBook* b = epub(v);
        return (b ? b->key : album_key(*s_, v)) >> 1;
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
    int col_of(int sec) const override { return has(sec) ? first_[sec] % kCols : 0; }
    int section_at(int row, int col) const override
    {
        HubRow h = cells_[(size_t)row * kCols + col];
        uint32_t v = h.v;
        return h.div ? (int)v : section(v);
    }
    bool is_letter(int row, int col) const override
    {
        size_t i = (size_t)row * kCols + col;
        return i < cells_.size() && cells_[i].div;
    }
    bool item(int row, int col, Kind& k, uint32_t& index) const override
    {
        size_t i = (size_t)row * kCols + col;
        if (row < 0 || col < 0 || i >= cells_.size() || cells_[i].div)
            return false;
        k = Kind::Album;
        index = cells_[i].v;
        return true;
    }
    bool tracks(int row, int col, std::vector<uint32_t>& out, uint32_t& start) const override
    {
        size_t i = (size_t)row * kCols + col;
        if (row < 0 || col < 0 || i >= cells_.size() || cells_[i].div || epub(cells_[i].v))
            return false;
        const LibAlbum& a = s_->album(cells_[i].v);
        out.clear();
        for (uint32_t k = 0; k < a.count; k++)
            out.push_back(s_->album_track(a.first + k));
        start = 0;
        return !out.empty();
    }

private:
    static constexpr int kCols = kGrid.cols;
    const ShelfBook* epub(uint32_t v) const { return books_ && books_->shelf ? books_->shelf->of(v) : nullptr; }
    int section(uint32_t v) const
    {
        const ShelfBook* b = epub(v);
        return b ? b->section : s_->album(v).section;
    }

    std::shared_ptr<const Snapshot> s_;
    std::shared_ptr<const BookGrid> books_;
    const Playing* lit_;
    RowTable table_;
    const std::vector<HubRow>& cells_;
    const int* first_;
};

class GenreModel : public Sectioned {
public:
    GenreModel(std::shared_ptr<const Snapshot> s, std::shared_ptr<const GenreList> list, const Playing* np)
        : Sectioned(std::move(s), table(*list)), list_(std::move(list)), lit_(np)
    {
    }
    void fill(int row, Row& out) const override
    {
        if (row < 0 || row >= count())
            return;
        HubRow h = rows_[row];
        uint32_t v = h.v;
        out.collection = true;
        if (h.div) {
            out.kind = Row::Divider;
            out.primary = section_letter((int)v);
            return;
        }
        out.kind = Row::Item;
        out.bold = true;
        out.ring = true;
        out.primary = s_->str(list_->rows[v].name);
        out.thumbs = v < list_->albums.size() ? &list_->albums[v] : nullptr;
        out.accent = lit_ && lit_->genre(s_->str(list_->rows[v].name));
    }
    bool collection() const override { return true; }
    uint64_t key(int row, int) const override
    {
        HubRow h = rows_[row];
        uint32_t v = h.v;
        return h.div ? kLetterKey | v : hash64(s_->str(list_->rows[v].name)) >> 1;
    }
    int section_at(int row, int) const override
    {
        HubRow h = rows_[row];
        uint32_t v = h.v;
        return h.div ? (int)v : list_->rows[v].section;
    }
    bool tracks(int row, int, std::vector<uint32_t>& out, uint32_t& start) const override
    {
        if (row < 0 || row >= count() || rows_[row].div)
            return false;
        out = genre_tracks(*s_, list_->rows[rows_[row].v].name);
        start = 0;
        return !out.empty();
    }

private:
    static RowTable table(const GenreList& l)
    {
        auto r = std::make_shared<SectionRows>();
        for (uint32_t i = 0; i < l.rows.size(); i++)
            r->push(l.rows[i].section, i);
        return r;
    }

    std::shared_ptr<const GenreList> list_;
    const Playing* lit_;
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
    bool collection() const override { return true; }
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

class FolderModel : public Sectioned {
public:
    FolderModel(std::shared_ptr<const Snapshot> s, std::shared_ptr<const Folders> f, uint32_t d, const Player* p,
                const Playing* np, Fonts* fonts)
        : Sectioned(std::move(s), table(f.get(), d)), f_(std::move(f)), d_(d), player_(p), lit_(np), fonts_(fonts)
    {
    }
    static RowTable table(const Folders* f, uint32_t d)
    {
        auto r = std::make_shared<SectionRows>();
        if (!f)
            return r;
        if (d)
            r->rows.push_back({kNone, false});
        const FolderDir& x = f->dir(d);
        for (uint32_t k = 0; k < x.children; k++)
            r->push(f->dir(x.child + k).section, k);
        for (uint32_t k = 0; k < x.own; k++)
            r->rows.push_back({x.children + k, false});
        return r;
    }
    int lead() const { return f_ && d_ ? 1 : 0; }
    bool label(int row) const { return row == 0 && lead(); }
    uint32_t folder_at(int row) const
    {
        if (row < 0 || row >= count() || label(row) || rows_[row].div || rows_[row].v >= f_->dir(d_).children)
            return kNone;
        return f_->dir(d_).child + rows_[row].v;
    }
    uint32_t song_at(int row) const { return rows_[row].v - f_->dir(d_).children; }
    int row_of_folder(uint32_t d) const
    {
        for (int r = 0; r < count(); r++)
            if (folder_at(r) == d)
                return r;
        return -1;
    }
    void fill(int row, Row& out) const override
    {
        if (row < 0 || row >= count())
            return;
        if (label(row)) {
            out.kind = Row::Label;
            out.primary.clear();
            for (uint32_t x = d_; x; x = f_->dir(x).parent)
                out.primary = std::string(f_->name(x)) + (out.primary.empty() ? "" : " / " + out.primary);
            if (fonts_)
                fit_label_path(*fonts_, out);
            return;
        }
        if (rows_[row].div) {
            out.kind = Row::Divider;
            out.primary = section_letter((int)rows_[row].v);
            return;
        }
        uint32_t d = folder_at(row);
        out.kind = Row::Item;
        if (d != kNone) {
            out.bold = true;
            out.primary = f_->name(d);
            out.secondary = count_label(f_->dir(d).total, "song", "songs");
            out.accent = lit_ && lit_->folder(d);
            return;
        }
        uint32_t k = song_at(row);
        uint32_t i = f_->own_track(d_, k);
        const LibTrack& t = s_->track(i);
        out.number = std::to_string(k + 1);
        out.primary = s_->str(t.title);
        out.secondary = s_->str(t.artist);
        out.lib_sub = true;
        out.accent = player_ && player_->track() == i;
    }
    uint64_t key(int row, int) const override
    {
        if (label(row))
            return kLabelKey;
        if (rows_[row].div)
            return kLetterKey | rows_[row].v;
        uint32_t d = folder_at(row);
        if (d != kNone)
            return kFolderKey | (hash64(f_->name(d)) >> 3);
        return s_->track(f_->own_track(d_, song_at(row))).id >> 1;
    }
    int section_at(int row, int) const override
    {
        if (row < 0 || row >= count() || !f_)
            return 0;
        if (rows_[row].div)
            return (int)rows_[row].v;
        const FolderDir& x = f_->dir(d_);
        uint32_t d = folder_at(row);
        if (d != kNone)
            return f_->dir(d).section;
        if (label(row) && count() > 1)
            return section_at(1, 0);
        return x.children ? f_->dir(x.child + x.children - 1).section : 0;
    }
    bool item(int row, int, Kind& k, uint32_t& index) const override
    {
        if (row < 0 || row >= count() || label(row) || rows_[row].div || folder_at(row) != kNone)
            return false;
        k = Kind::Song;
        index = f_->own_track(d_, song_at(row));
        return true;
    }
    bool tracks(int row, int, std::vector<uint32_t>& out, uint32_t& start) const override
    {
        if (row < 0 || row >= count() || label(row) || rows_[row].div)
            return false;
        uint32_t d = folder_at(row);
        out = f_->tracks(d != kNone ? d : d_);
        start = d != kNone ? 0 : f_->dir(d_).total - f_->dir(d_).own + song_at(row);
        return !out.empty();
    }

private:
    std::shared_ptr<const Folders> f_;
    uint32_t d_;
    const Player* player_;
    const Playing* lit_;
    Fonts* fonts_;
};

class QueryModel : public SectionModel {
public:
    QueryModel(std::unique_ptr<SectionModel> in, std::string query) : in_(std::move(in)), query_(std::move(query)) {}
    int hits() const { return in_->count(); }
    int count() const override { return in_->count() + 1; }
    int cells(int row) const override { return row == 0 ? 1 : in_->cells(row - 1); }
    bool collection() const override { return in_->collection(); }
    void fill(int row, Row& out) const override
    {
        if (row > 0) {
            in_->fill(row - 1, out);
            return;
        }
        out.kind = Row::Item;
        out.primary = query_;
    }
    uint64_t key(int row, int col) const override { return row == 0 ? kQueryKey : in_->key(row - 1, col); }
    bool find(uint64_t key, int& row, int& col) const override
    {
        if (key == kQueryKey) {
            row = col = 0;
            return true;
        }
        if (!in_->find(key, row, col))
            return false;
        row++;
        return true;
    }
    bool has(int sec) const override { return in_->has(sec); }
    int row_of(int sec) const override { return in_->has(sec) ? in_->row_of(sec) + 1 : -1; }
    int col_of(int sec) const override { return in_->col_of(sec); }
    int section_at(int row, int col) const override
    {
        if (row > 0)
            return in_->section_at(row - 1, col);
        return in_->count() ? in_->section_at(0, 0) : 0;
    }
    bool is_letter(int row, int col) const override { return row > 0 && in_->is_letter(row - 1, col); }
    bool song() const override { return in_->song(); }
    bool item(int row, int col, Kind& k, uint32_t& index) const override
    {
        return row > 0 && in_->item(row - 1, col, k, index);
    }
    bool tracks(int row, int col, std::vector<uint32_t>& out, uint32_t& start) const override
    {
        return row > 0 && in_->tracks(row - 1, col, out, start);
    }

private:
    std::unique_ptr<SectionModel> in_;
    std::string query_;
};

}

Hub::Hub(Fonts& f, TileCache& t, GlyphCache& g, HubSet set, bool box)
    : fonts_(f), tiles_(t), glyphs_(g), set_(set), box_(box), lit_(set != HubSet::Books)
{
    line_.reserve(kRunReserve);
    for (ListView& p : panes_)
        p.set_fonts(&fonts_);
}

Hub::~Hub() = default;

void Hub::measure(const char* word)
{
    const char** names = set_ == HubSet::Search ? kSearchNames : set_ == HubSet::Books ? kBookNames : kPivotNames;
    std::vector<const char*> shown;
    for (int i = 0; i < pivots(); i++)
        if (!lists_gone() || i != kListPivot)
            shown.push_back(names[i]);
    chrome_.measure(fonts_, word, std::move(shown));
    chrome_.set_active(shown_of(pivot_));
}

void Hub::set_lists(bool on)
{
    if (set_ != HubSet::Music || on == lists_on_)
        return;
    if (!on && pivot_ == kListPivot)
        set_pivot(kArtistPivot);
    lists_on_ = on;
    measure("music");
    dirty_ = true;
}

void Hub::start()
{
    measure(set_ == HubSet::Search ? "search" : set_ == HubSet::Books ? "books" : "music");
    if (!snap_)
        set_library(Snapshot::empty(), 0);
}

void Hub::set_library(std::shared_ptr<const Snapshot> s, int64_t now, std::shared_ptr<const Folders> f)
{
    if (set_ == HubSet::Search) {
        set_search(std::move(s), nullptr, query_, now);
        return;
    }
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
        while (k < p.children && folder_order(folders_->name(p.child + k), gone.c_str()))
            k++;
        land = (int)std::min(k, p.children ? p.children - 1 : 0);
    }
    size_t depth = !folders_ || at.empty() ? 0 : 1 + std::count(at.begin(), at.end(), '/');
    levels_.resize(std::min(levels_.size(), depth));
    build(now);
    if (land >= 0)
        show_folder(folder_, folders_->dir(folder_).child + (uint32_t)land, now);
}

void Hub::set_shelf(std::shared_ptr<const ShelfList> s, int64_t now)
{
    if (s == shelf_)
        return;
    shelf_ = std::move(s);
    if (snap_)
        build(now);
}

bool Hub::rows_ahead() const { return keys_ && keys_->of(snap_); }

std::unique_ptr<SectionModel> Hub::artist_model(std::shared_ptr<const SearchHits> h) const
{
    if (!h)
        return std::make_unique<ArtistModel>(snap_, &lit_, list_,
                                             list_                                ? list_->table
                                             : rows_ahead() && keys_->artist_rows ? keys_->artist_rows
                                                                                  : artist_rows(*snap_, nullptr));
    return wrap_query(std::make_unique<ArtistModel>(snap_, &lit_, list_, ArtistModel::hits(*snap_, *h)));
}

std::unique_ptr<SectionModel> Hub::wrap_query(std::unique_ptr<SectionModel> m) const
{
    if (!boxed())
        return m;
    return std::make_unique<QueryModel>(std::move(m), query_);
}

void Hub::set_artists(std::shared_ptr<const AlbumArtistList> l, int64_t now, bool rebuild)
{
    artists_ = std::move(l);
    std::shared_ptr<const AlbumArtistList> was = list_;
    list_ = artists_ && artists_->of(snap_) ? artists_ : nullptr;
    int p = set_ == HubSet::Search ? kSearchArtistPivot : kArtistPivot;
    if (!rebuild || list_ == was || !models_[p])
        return;
    lit_.update(playing_, snap_, folders_, list_.get());
    std::shared_ptr<const SearchHits> h;
    if (set_ == HubSet::Search)
        h = hits_ ? hits_ : std::make_shared<const SearchHits>();
    std::unique_ptr<SectionModel> m = artist_model(std::move(h));
    panes_[p].reset_model(m.get(), now);
    models_[p] = std::move(m);
    dirty_ = true;
}

void Hub::build(int64_t now, const uint64_t* keys)
{
    list_ = artists_ && artists_->of(snap_) ? artists_ : nullptr;
    lit_.update(playing_, snap_, folders_, list_.get());
    std::unique_ptr<SectionModel> next[kPivots];
    if (set_ == HubSet::Search) {
        std::shared_ptr<const SearchHits> h = hits_ ? hits_ : std::make_shared<const SearchHits>();
        next[kSearchArtistPivot] = artist_model(h);
        next[kSearchAlbumPivot] = wrap_query(std::make_unique<AlbumModel>(snap_, &lit_, AlbumModel::hits(*snap_, *h)));
        next[kSearchSongPivot] =
            wrap_query(std::make_unique<SongModel>(snap_, playing_, SongModel::hits(*snap_, *h), h));
    } else if (set_ == HubSet::Books) {
        std::shared_ptr<const BookGrid> g = book_grid(*snap_, shelf_);
        next[kAlbumPivot] = std::make_unique<AlbumModel>(snap_, &lit_, AlbumModel::books(*snap_, *g), g);
    } else {
        next[kArtistPivot] = artist_model(nullptr);
        next[kAlbumPivot] = std::make_unique<AlbumModel>(
            snap_, &lit_, rows_ahead() && keys_->album_rows ? keys_->album_rows : album_rows(*snap_));
        next[kSongPivot] = std::make_unique<SongModel>(
            snap_, playing_, rows_ahead() && keys_->song_rows ? keys_->song_rows : song_rows(*snap_));
        next[kGenrePivot] =
            std::make_unique<GenreModel>(snap_, genres_ ? genres_->get(snap_) : genre_list(snap_), &lit_);
        auto lists = std::make_unique<ListsModel>();
        lists->rows.take(lists_);
        lists->rows.player = player_;
        lists->rows.favs = favs_;
        next[kListPivot] = std::move(lists);
        next[kFolderPivot] = std::make_unique<FolderModel>(snap_, folders_, folder_, playing_, &lit_, &fonts_);
    }
    for (int i = 0; i < pivots(); i++) {
        bool grid = grid_pivot(i);
        if (!models_[i]) {
            fx pitch = grid                    ? kept_u(kGrid.pitch)
                       : next[i]->collection() ? tok::rowCollection
                       : next[i]->song()       ? tok::rowSong
                                               : sz().rowHeight;
            panes_[i].box_row = boxed();
            panes_[i].attach(next[i].get(), pitch, tok::page_contentTop, content_bottom());
            panes_[i].set_above(tok::page_contentTop - clip_top());
            panes_[i].press_rows = true;
            panes_[i].box_l = tok::hubEdge - tok::searchBoxInset;
            panes_[i].box_r = canvas_w() - tok::hubEdge;
            panes_[i].box_h = tok::searchBoxH;
            if (grid) {
                panes_[i].cell_h = kept_u(kGrid.cell_h);
                panes_[i].cell_w = kGrid.tile;
                panes_[i].cell_x.clear();
                for (int c = 0; c < kGrid.cols; c++)
                    panes_[i].cell_x.push_back(kept_u(kGrid.x + c * (kGrid.tile + kGrid.gap)));
            }
        } else if (keys) {
            panes_[i].reset_model(next[i].get(), now, keys[i]);
        } else {
            panes_[i].reset_model(next[i].get(), now);
        }
        models_[i] = std::move(next[i]);
    }
    grid_off_ = panes_[album_pivot()].offset();
    grid_up_ = false;
    dirty_ = true;
}

void Hub::set_search(std::shared_ptr<const Snapshot> s, std::shared_ptr<const SearchHits> h, const std::string& query,
                     int64_t now)
{
    if (!h && hits_ && query == query_) {
        for (int i = 0; i < pivots(); i++)
            keep_[i] = panes_[i].focus_key();
        kept_ = true;
    }
    bool keep = h && kept_ && query == query_;
    if (h || query != query_)
        kept_ = false;
    snap_ = std::move(s);
    hits_ = std::move(h);
    query_ = query;
    if (set_ == HubSet::Search && !box_ && query_ != chrome_.word())
        measure(query_.c_str());
    build(now, keep ? keep_ : nullptr);
}

bool Hub::on_query() const { return boxed() && models_[pivot_] && panes_[pivot_].focus_row() == 0; }

bool Hub::letter_pressed() const
{
    const ListView& pane = panes_[pivot_];
    const SectionModel* m = scan_shown() ? nullptr : models_[pivot_].get();
    int r = pane.pressed_row();
    return m && r >= 0 && !query_row(r) && m->is_letter(r, pane.pressed_col());
}

bool Hub::query_pressed() const
{
    return boxed() && !scan_shown() && models_[pivot_] && panes_[pivot_].pressed_row() == 0;
}

int Hub::hit_rows(int p) const
{
    const SectionModel* m = models_[p].get();
    if (!m)
        return 0;
    return boxed() ? static_cast<const QueryModel*>(m)->hits() : m->count();
}

const char* Hub::pane_name(int p) const
{
    return set_ == HubSet::Search ? kSearchPanes[box_][p] : set_ == HubSet::Books ? "books" : kPivotNames[p];
}

int Hub::hit_pivot() const
{
    if (set_ == HubSet::Search && hit_rows(pivot_))
        return pivot_;
    for (int i = 0; set_ == HubSet::Search && i < pivots(); i++)
        if (hit_rows(i))
            return i;
    return -1;
}

bool Hub::on_folder() const
{
    return pivot_ == kFolderPivot &&
           static_cast<const FolderModel*>(models_[kFolderPivot].get())->folder_at(panes_[kFolderPivot].focus_row()) != kNone;
}

void Hub::show_folder(uint32_t d, uint32_t focus, int64_t now, const FolderLevel* at)
{
    folder_ = d;
    auto m = std::make_unique<FolderModel>(snap_, folders_, d, playing_, &lit_, &fonts_);
    ListView& pane = panes_[kFolderPivot];
    pane.reset_model(m.get(), now, 0);
    int row = m->row_of_folder(focus), back = -1, c = 0;
    pos64 view = pane.bottom() - pane.top();
    bool kept = at && m->find(at->key, back, c) && at->place >= 0 && at->place + pane.row_h(back) <= view;
    if (kept)
        row = back;
    else if (row < 0)
        row = m->lead();
    models_[kFolderPivot] = std::move(m);
    pane.set_focus(row, 0, now, false);
    if (kept) {
        pane.set_view(pane.row_top(back) - at->place);
    } else {
        int f = pane.focus_row();
        pane.slot(f);
        pos64 off = pane.row_top(f + 1) - view;
        if (off <= 0) {
            pane.scroll().set(0);
            pane.table_view(0);
            off = pane.row_top(f + 1) - view;
        }
        if (off > 0)
            pane.set_view(off);
    }
    dirty_ = true;
}

int Hub::row_of_folder(uint32_t d) const
{
    auto* m = static_cast<const FolderModel*>(models_[kFolderPivot].get());
    return m ? m->row_of_folder(d) : -1;
}

void Hub::folder_root(int64_t now)
{
    levels_.clear();
    if (folders_ && folder_ != 0)
        show_folder(0, kNone, now);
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
    ListView& pane = panes_[kFolderPivot];
    auto* m = static_cast<const FolderModel*>(models_[kFolderPivot].get());
    levels_.push_back({pane.row_top(pane.focus_row()) - pane.scroll().target(), pane.focus_key()});
    show_folder(m->folder_at(pane.focus_row()), kNone, now);
    return true;
}

bool Hub::up(int64_t now)
{
    if (pivot_ != kFolderPivot || !folders_ || folder_ == 0 || scan_shown())
        return false;
    if (motion_.active(now))
        land();
    uint32_t from = folder_, to = folders_->dir(from).parent;
    FolderLevel at{};
    bool kept = !levels_.empty();
    if (kept) {
        at = levels_.back();
        levels_.pop_back();
    }
    show_folder(to, from, now, kept ? &at : nullptr);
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

void Hub::follow_list(const std::string& from, const std::string& to)
{
    if (auto* m = static_cast<ListsModel*>(models_[kListPivot].get()))
        m->rows.follow(from, to);
}

void Hub::made_list(const std::string& source)
{
    if (auto* m = static_cast<ListsModel*>(models_[kListPivot].get()))
        m->rows.made(source);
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
    return pl != player_ || (pl && (pl->slots() != slots_ || pl->origin() != origin_)) ||
           (favs_ && favs_->rev() != fav_rev_);
}

void Hub::sync_lists(const Player* pl)
{
    player_ = pl;
    slots_ = pl ? pl->slots() : 0;
    origin_ = pl ? pl->origin() : std::string();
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
    lit_.update(playing_, snap_, folders_, list_.get());
    for (ListView& p : panes_)
        p.invalidate();
    dirty_ = true;
}

void Hub::set_pivot(int p)
{
    p = std::clamp(p, 0, pivots() - 1);
    if (lists_gone() && p == kListPivot)
        p = kArtistPivot;
    if (p == pivot_)
        return;
    motion_.end();
    tiles_.leave(&panes_[pivot_]);
    panes_[pivot_].scroll().land();
    pivot_ = p;
    chrome_.set_active(shown_of(p));
    dirty_ = true;
}

void Hub::open_first(int64_t now, int p)
{
    if (p < 0)
        p = set_ == HubSet::Search ? kSearchArtistPivot : kAlbumPivot;
    set_pivot(p);
    panes_[pivot_].set_focus(0, 0, now, false);
    panes_[pivot_].scroll().set(0);
    dirty_ = true;
}

void Hub::draw_text(Canvas& c, const TextStyle& st, const std::string& s, int x64, int base, int a, Rect clip, const Zoom& z,
                    uint32_t color)
{
    if (!draw_clipped(c, fonts_, st, s, x64, base, a, clip, z, color))
        retry_ = true;
}

void Hub::draw_hint(Canvas& c, const std::string& s, int base, Rect clip, size_t k)
{
    TextStyle st = role::quickplayHint.style();
    bool ready = fonts_.faces_ready();
    if (s != hint_s_[k] || ready != hint_ready_[k] || st.px != hint_px_[k]) {
        wrap_block(fonts_, st, s, to64(canvas_w() - tok::hubEdge) - to64(tok::hubEdge),
                   {1, (size_t)((k ? tok::hubStepLines : tok::textLines) >> kFxBits)}, hint_b_[k]);
        hint_s_[k] = s;
        hint_ready_[k] = ready;
        hint_px_[k] = st.px;
    }
    PageInk ink(c, InkRole::Sub, kPgStatus, base);
    if (!draw_block(c, fonts_, st, s, hint_b_[k], to64(tok::hubEdge), base, px(tok::qpHintPitch), clip, false, kWhite,
                    alpha256(role::quickplayHint.alpha)))
        retry_ = true;
}

template <class F> void Hub::each_row_thumb(const Row& r, F&& f)
{
    int side = std_px(tok::rowThumb), gap = std_px(tok::rowThumbGap), right = px(canvas_w() - tok::edge);
    int x = row_thumbs_x(fonts_, r);
    for (uint32_t album : *r.thumbs) {
        if (x + side > right)
            break;
        f(album, x, side);
        x += side + gap;
    }
}

template <class F> void Hub::each_art(F&& f, const AskRows& asks)
{
    ListView& pane = panes_[pivot_];
    if (hub_status_shown() || !pane.model() || scan_shown() || pane.model()->count() <= 0)
        return;
    bool grid = grid_pivot(pivot_);
    pane.settle_view();
    int first = pane.first_visible(), last = pane.last_visible(), cols = (int)pane.cell_x.size();
    int thumb_rank = 0, band_rank = kBandRank;
    for (int r = pane.first_drawn(); r <= last; r++) {
        int top = pane.row_px(r);
        Row& row = pane.slot(r);
        if (query_row(r))
            continue;
        if (grid_row(r, grid)) {
            int rank = r < first ? -1 : asks.rank_of(r) * cols;
            for (int i = 0; i < row.ncells; i++) {
                if (!grid_art(row.cells[i], r >= first))
                    continue;
                int x = px(pane.cell_x[i]);
                Scope scope(Fit::Std, "hub.grid");
                int tile = std_px(kGrid.tile);
                f(row.cells[i].album, tile, Rect{x, top, x + tile, top + tile}, rank + i, false);
            }
        } else if (row.kind != Row::Label && thumbs_row(row, grid)) {
            int& rank = r < first ? band_rank : thumb_rank;
            int y = row_thumbs_top(row, top);
            each_row_thumb(row, [&](uint32_t album, int x, int side) {
                f(album, side, Rect{x, y, x + side, y + side}, rank++, true);
            });
        }
    }
}

void Hub::draw_grid_row(Canvas& c, const Row& r, int top, int row, bool hide_focus, int64_t now, int rank,
                        uint32_t hidden)
{
    ListView& pane = panes_[pivot_];
    for (int i = 0; i < r.ncells; i++) {
        const Cell& cell = r.cells[i];
        if (rank < 0 && cell.letter)
            continue;
        int x = px(pane.cell_x[i]);
        Scope scope(Fit::Std, "hub.grid");
        int tile = std_px(kGrid.tile);
        bool focused = !hide_focus && row == pane.focus_row() && i == pane.focus_col();
        Rect t{x, top, x + tile, top + tile};
        fx framed = pane.press_frame(row, i, now);
        if (cell.letter) {
            int bw = px(focused ? tok::letterTileBorderFocused : tok::letterTileBorder);
            int ba = alpha256(focused ? tok::alpha_full : tok::letterTileBorderAlpha);
            PageInk ink(c, InkRole::Tile, kPgTile, tile_line(t));
            draw_letter_tile(c, t, bw, ba, palette(ui_scheme()).bg, {});
            if (framed > 0)
                glows_.push_back({t, 0, bw, framed, c.clip()});
            TextStyle ls = letter_role().style();
            int w = fonts_.width64(ls, cell.title.c_str());
            draw_text(c, ls, cell.title, (x + tile - px(tok::letterInsetX)) * 64 - w, top + tile - px(tok::letterInsetBaseline),
                      alpha256(letter_role().alpha), t, {}, kWhite);
            continue;
        }
        CoverTile cover = CoverTile::Wait;
        const Image* img = grid_art(cell, rank >= 0)
                               ? tiles_.get_list(cell.album, tile, &pane, now, rank + i, &cover, t)
                               : nullptr;
        if (rank >= 0 && cell.album != hidden && grid_art(cell, true) && !twin_)
            art_cells_.push_back({t, tile, cell.album, {}, !img});
        if (rank >= 0 && cell.album != hidden) {
            PageInk ink(c, InkRole::Tile, kPgTile, tile_line(t));
            if (!draw_art_tile(c, fonts_, img, cover == CoverTile::None, cell.title, t, focused ? px(tok::focus_border) : 0,
                               role::boxCaptionLib, tok::boxLines >> kFxBits))
                retry_ = true;
            if (img)
                glow_holes_.push_back(t);
            if (framed > 0) {
                GlowRec g = tile_glow(img, cover == CoverTile::None, t, framed);
                g.clip = c.clip();
                glows_.push_back(g);
            }
        }
        if (!draw_caption(c, fonts_, cell, t, focused))
            retry_ = true;
    }
}

bool Hub::hub_status_shown() const { return !status_.empty() && set_ != HubSet::Search; }

bool Hub::scan_shown() const { return scanning_ && snap_ && snap_->tracks() == 0 && status_.empty(); }

const std::string& Hub::line(int p) const
{
    line_.clear();
    if (scan_shown()) {
        int found = found_held_ && found_drawn_ >= 0 ? found_drawn_ : found_;
        line_.assign("scanning ").append(count_label((uint32_t)found, "song", "songs"));
        return line_;
    }
    if (!status_.empty() || set_ == HubSet::Search || !ready_ || !snap_ || (set_ == HubSet::Music && p == kListPivot))
        return line_;
    int n = panes_[p].model() ? panes_[p].model()->count() : 0;
    if (set_ == HubSet::Books) {
        if (!n)
            line_.assign(empty_line(set_, p));
        return line_;
    }
    if (!n && (p == kGenrePivot || !snap_->music_tracks()))
        line_.assign(empty_line(set_, p));
    return line_;
}

std::string Hub::empty_line(HubSet set, int p)
{
    return std::string("no ") + (set == HubSet::Books ? kBookNames[0] : kPivotNames[p]);
}

std::string Hub::next_step() const
{
    if (set_ == HubSet::Search)
        return {};
    if (!status_.empty())
        return card_step_;
    if (set_ == HubSet::Music && pivot_ != kGenrePivot && snap_ && !snap_->music_tracks() && !scan_shown() &&
        !line(pivot_).empty())
        return fault_ == ScanFault::None ? board::kMusicHint : fault_ == ScanFault::Room ? kNoRoom : "scan failed";
    return {};
}

void Hub::set_scan(bool scanning, int found)
{
    bool was = scan_shown();
    if (scanning != scanning_ || found < found_)
        found_drawn_ = -1;
    scanning_ = scanning;
    found_ = found;
    if (scan_shown() != was)
        text_changed();
}

bool Hub::scan_stale(int64_t now) const
{
    return scan_shown() && found_ != found_drawn_ && now - scan_at_ >= (tok::motion_progress >> kFxBits);
}

int64_t Hub::scan_wake() const
{
    return scan_shown() && found_ != found_drawn_ ? scan_at_ + (tok::motion_progress >> kFxBits) : -1;
}

fx Hub::clip_top() { return tok::page_pivotBaseline + tok::page_listClipDrop; }

Rect Hub::content_area() { return Rect{0, px(clip_top()), kPortraitW, px(content_bottom())}; }

bool Hub::row_thumb(int row, Rect& r, uint32_t& album)
{
    ListView& pane = panes_[pivot_];
    if (grid_pivot(pivot_) || !pane.model() || row < pane.first_visible() || row > pane.last_visible())
        return false;
    Row& rw = pane.slot(row);
    if (rw.kind != Row::Item || !rw.thumbs || rw.thumbs->empty())
        return false;
    int y = row_thumbs_top(rw, pane.row_px(row));
    bool any = false;
    each_row_thumb(rw, [&](uint32_t al, int x, int side) {
        if (any)
            return;
        any = true;
        r = Rect{x, y, x + side, y + side};
        album = al;
    });
    return any && y >= px(clip_top()) && r.y1 <= px(content_bottom());
}

uint64_t Hub::thumb_stamp()
{
    uint64_t h = stamp_mix({(uint64_t)pivot_, hidden_});
    each_art([&](uint32_t album, int px, Rect, int, bool) {
        uint32_t gen = 0;
        CoverTile cover = tiles_.album_cover(album, px, &gen);
        h = stamp_mix({h, album, (uint64_t)cover, gen});
    });
    return h;
}

uint64_t Hub::row_thumb_stamp(int row)
{
    ListView& pane = panes_[pivot_];
    Row& r = pane.slot(row);
    uint64_t h = hidden_;
    if (thumbs_row(r, grid_pivot(pivot_)))
        each_row_thumb(r, [&](uint32_t album, int, int side) {
            uint32_t gen = 0;
            CoverTile cover = tiles_.album_cover(album, side, &gen);
            h = stamp_mix({h, album, (uint64_t)cover, gen});
        });
    return h;
}

uint64_t Hub::row_art_stamp(int row)
{
    ListView& pane = panes_[pivot_];
    if (!grid_row(row, grid_pivot(pivot_)))
        return row_thumb_stamp(row);
    Row& r = pane.slot(row);
    bool ranked = row >= pane.first_visible();
    Scope scope(Fit::Std, "hub.grid");
    int tile = std_px(kGrid.tile);
    uint64_t h = hidden_;
    for (int i = 0; i < r.ncells; i++) {
        if (!grid_art(r.cells[i], ranked))
            continue;
        uint32_t gen = 0;
        CoverTile cover = tiles_.album_cover(r.cells[i].album, tile, &gen);
        h = stamp_mix({h, r.cells[i].album, (uint64_t)cover, gen});
    }
    return h;
}

#ifndef FD_ALSA
std::vector<uint32_t> Hub::shot_art_albums()
{
    std::vector<uint32_t> out;
    each_art([&](uint32_t album, int, Rect, int, bool) { out.push_back(album); });
    return out;
}
#endif

bool Hub::letter_tile(int row, Rect& r)
{
    ListView& pane = panes_[pivot_];
    if (grid_pivot(pivot_) || !pane.model() || row < pane.first_visible() || row > pane.last_visible())
        return false;
    Row& rw = pane.slot(row);
    if (rw.kind != Row::Divider)
        return false;
    r = divider_tile(fonts_, rw, pane.row_px(row));
    return true;
}

void Hub::draw_row_thumbs(Canvas& c, const Row& r, int top, int64_t now, int& rank, fx press)
{
    int h = px(tok::rowCollection) + r.lines.add[0] + r.lines.add[1], y = row_thumbs_top(r, top);
    Zoom z{press, kPortraitW * 32, top * 64 + h * 32};
    ListView& pane = panes_[pivot_];
    each_row_thumb(r, [&](uint32_t album, int x, int side) {
        const Image* img =
            tiles_.get_list(album, side, &pane, now, rank++, nullptr, Rect{x, y, x + side, y + side});
        if (album != hidden_ && !twin_)
            art_cells_.push_back({Rect{x, y, x + side, y + side}, side, album, {}, !img});
        if (img && album != hidden_) {
            Rect t{x, y, x + side, y + side};
            PageInk ink(c, InkRole::Tile, kPgTile, tile_line(t));
            draw_art_tile(c, img, t, 0, z);
        }
    });
}

void Hub::draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered)
{
    if (!twin_)
        art_cells_.clear();
    Rect area = content_area();
    Rect edge{0, area.y0 - px(tok::focus_border), kPortraitW, px(content_bottom())};
    Rect keep = c.clip();
    c.set_clip(edge.intersect(keep));
    page_ground(c, edge, ui_scheme());
    c.set_clip(area.intersect(keep));
    int hint = px64((pos64)tok::page_contentTop + tok::qpHintDrop) + panes_[pivot_].paint_dy();
    auto step = [&] {
        std::string s = next_step();
        if (!s.empty())
            draw_hint(c, s, hint + (int)hint_b_[0].lines.size() * px(tok::qpHintPitch), area, 1);
    };
    if (hub_status_shown()) {
        draw_hint(c, status_, hint, area);
        step();
        c.set_clip(keep);
        return;
    }
    const std::string& text = line(pivot_);
    if (!text.empty()) {
        draw_hint(c, text, hint, area);
        step();
        if (scan_shown() && !twin_) {
            found_drawn_ = found_;
            scan_at_ = now;
        }
    }
    ListView& pane = panes_[pivot_];
    int n = pane.model() && !scan_shown() ? pane.model()->count() : 0;
    if (n > 0) {
        pane.settle_view();
        int first = pane.first_visible(), drawn = pane.first_drawn(), last = pane.last_visible();
        bool grid = grid_pivot(pivot_);
        if (grid && !twin_ && pane.offset() != grid_off_)
            grid_up_ = pane.offset() < grid_off_;
        if (grid && !twin_)
            grid_off_ = pane.offset();
        bool down = grid && !grid_up_ && pane.moving();
        int cols = (int)pane.cell_x.size();
        int budget = tiles_.ask_rows(std_px(kGrid.tile), kGrid.cols);
        AskRows asks = grid ? pane.asks(down, grid_up_, kAheadRows, budget) : AskRows{};
        int thumb_rank = 0, band_rank = kBandRank;
        glows_.clear();
        glow_holes_.clear();
        for (int r = drawn; r <= last; r++) {
            int top = pane.row_px(r);
            Row& row = pane.slot(r);
            if (query_row(r)) {
                fx a = pane.row_alpha(r, now, tok::type_listPrimary_alpha, tok::type_listPrimary_alphaDim);
                if (!draw_search_box(c, fonts_, row.primary, top, pane.box_l, pane.box_r, a, pane.glow(r, now),
                                     now, row.hide))
                    retry_ = true;
            } else if (grid_row(r, grid)) {
                c.set_clip((top >= area.y0 ? edge : area).intersect(keep));
                draw_grid_row(c, row, top, r, hide_focus, now, r < first ? -1 : asks.rank_of(r) * cols, hidden_);
                c.set_clip(area.intersect(keep));
            } else if (row.kind == Row::Label) {
                if (!draw_label_row(c, fonts_, row, top))
                    retry_ = true;
            } else if (!draw_list_row(c, fonts_, &glyphs_, row, top,
                                    row.bold ? pane.row_alpha(r, now, tok::type_listPlaylist_alpha, tok::type_listPlaylist_alphaDim)
                                             : pane.row_alpha(r, now, tok::type_listPrimary_alpha, tok::type_listPrimary_alphaDim),
                                    !hide_focus && r == pane.focus_row(), pane.glow(r, now),
                                    now, !hide_focus && !covered))
                retry_ = true;
            if (thumbs_row(row, grid))
                draw_row_thumbs(c, row, top, now, r < first ? band_rank : thumb_rank, pane.press_draw(r, 0, now));
        }
        draw_press_glows(c, glows_, glow_holes_);
        tile_tail(asks, grid, thumb_rank > 0 || band_rank > kBandRank, now);
        if (grid && !twin_)
            grid_bottom(last, n);
    }
    if (set_ == HubSet::Search && hits_ && pane.model() && !scan_shown() && !hit_rows(pivot_)) {
        std::string word = std::string("no ") + chrome_.name(pivot_) + " found";
        draw_hint(c, word,
                  boxed() ? px64(pane.row_h(0) + tok::qpHintDrop) + pane.view_px() : hint, area);
    }
    c.set_clip(keep);
}

void Hub::tile_tail(const AskRows& asks, bool grid, bool rows, int64_t now)
{
    ListView& pane = panes_[pivot_];
    int cols = (int)pane.cell_x.size();
    for (int i = 0; i < asks.n; i++)
        for (int col = 0; col < cols; col++) {
            Kind k;
            uint32_t album = kNone;
            if (models_[pivot_]->item(asks.row[i], col, k, album) && k == Kind::Album)
                tiles_.ask(album, std_px(kGrid.tile), asks.rank[i] * cols + col);
        }
    if (grid) {
        pane.log_fling(pane_name(pivot_));
        tiles_.keep(&pane, pane_name(pivot_), now, pane.offset(), !pane.moving());
    } else if (rows)
        tiles_.keep(&pane, pane_name(pivot_), now, pane.offset(), !pane.moving());
}

void Hub::grid_bottom(int last, int n)
{
    if (last != n - 1 || bottom_said_ || !log_info_on())
        return;
    bottom_said_ = true;
    log_info("funeos: %s grid bottom row %d shown\n", pane_name(pivot_), last);
}

bool Hub::cell_rects(int row, int col, Rect& tile, Rect& title)
{
    ListView& pane = panes_[pivot_];
    int n = pane.model() ? pane.model()->count() : 0;
    if (!grid_pivot(pivot_) || row < 0 || row >= n || query_row(row))
        return false;
    const Row& r = pane.slot(row);
    if (col < 0 || col >= r.ncells || r.cells[col].letter)
        return false;
    int top = pane.row_px(row), x = px(pane.cell_x[(size_t)col]);
    Scope scope(Fit::Std, "hub.grid");
    int side = std_px(kGrid.tile);
    TextStyle ts = caption_role().style();
    if (r.cells[col].accent)
        accent_bold(ts);
    int down = title_edge_[(row + col) & 1].at(fonts_, ts, r.cells[col].title.c_str()).down;
    tile = Rect{x, top, x + side, top + side};
    title = Rect{0, top + side, kPortraitW,
                 std::min(caption_base(fonts_, r.cells[col], tile) + down,
                          top + side + px(tok::tileCaptionBand))};
    return true;
}

void Hub::list_live(int64_t now)
{
    art_cells_.clear();
    ListView& pane = panes_[pivot_];
    int n = pane.model() && !scan_shown() && !hub_status_shown() ? pane.model()->count() : 0;
    if (n <= 0)
        return;
    bool grid = grid_pivot(pivot_), thumbs = false;
    if (grid && pane.offset() != grid_off_)
        grid_up_ = pane.offset() < grid_off_;
    if (grid)
        grid_off_ = pane.offset();
    bool down = grid && !grid_up_ && pane.moving();
    int budget = tiles_.ask_rows(std_px(kGrid.tile), kGrid.cols);
    AskRows asks = grid ? pane.asks(down, grid_up_, kAheadRows, budget) : AskRows{};
    each_art(
        [&](uint32_t album, int side, Rect at, int rank, bool thumb) {
            tiles_.get_list(album, side, &pane, now, rank);
            thumbs = thumbs || thumb;
            if (album != hidden_)
                art_cells_.push_back({at, side, album, {}});
        },
        asks);
    tile_tail(asks, grid, thumbs, now);
    if (grid)
        grid_bottom(pane.last_visible(), n);
}

void Hub::warm_track(Fonts& f, const std::string& title, const std::string& artist, const std::string& album,
                     std::vector<WarmText>& out)
{
    Row r;
    r.primary = title;
    r.secondary = artist;
    r.accent = true;
    list_row_lines(f, r, r.lines);
    warm_list_row(r, out);
    r.song = true;
    r.album = album;
    list_row_lines(f, r, r.lines);
    warm_list_row(r, out);
}

void Hub::warm_playing(std::vector<WarmText>& out) const
{
    if (!playing_ || !snap_)
        return;
    uint32_t t = playing_->track();
    if (t >= snap_->tracks())
        return;
    const LibTrack& tr = snap_->track(t);
    const char* album = tr.album < snap_->albums() ? snap_->str(snap_->album(tr.album).title) : "";
    warm_track(fonts_, snap_->str(tr.title), snap_->str(tr.artist), album, out);
}

std::vector<int> Hub::warm_order() const
{
    int n = pivots() - (lists_gone() ? 1 : 0), at = shown_of(pivot_);
    std::vector<int> order{pivot_};
    for (int d = 1; d <= (n - 1) / 2; d++)
        for (int s : {-d, d})
            order.push_back(pivot_at(((at + s) % n + n) % n));
    if (n > 1 && n % 2 == 0)
        order.push_back(pivot_at(((at + n / 2) % n + n) % n));
    return order;
}

void Hub::warm_pivot(int p, std::vector<WarmText>& out)
{
    if (p < 0 || p >= pivots() || !models_[p])
        return;
    warm_rows(p, panes_[p].first_drawn(), panes_[p].last_visible(), out);
}

void Hub::warm_rows(int p, int r0, int r1, std::vector<WarmText>& out)
{
    ListView& pane = panes_[p];
    int n = pane.model() && pane.pitch() > 0 ? pane.model()->count() : 0;
    for (int r = std::max(r0, 0); r < n && r <= r1; r++) {
        Row& row = pane.slot(r);
        if (query_row(r)) {
            if (!row.hide)
                warm_search_box(row.primary, out);
        } else if (grid_pivot(p))
            warm_grid_row(row, tiles_, out);
        else
            warm_list_row(row, out);
    }
}

void Hub::warm(std::vector<WarmText>& out)
{
    warm_playing(out);
    for (int p : warm_order())
        warm_pivot(p, out);
    JumpGrid::warm(out);
}

void Hub::to_top(int64_t now)
{
    ListView& pane = panes_[pivot_];
    if (on_label(0) && pane.focus_row() == 1 && pane.offset() == 0 && !pane.scroll().moving())
        return;
    if (!pane.to_top(now))
        return;
    if (pivot_ == kFolderPivot)
        skip_label(now);
    dirty_ = true;
}

void Hub::switch_pivot(int p, int64_t now, int dir)
{
    int n = pivots();
    if (n <= 1)
        return;
    p = std::clamp(p, 0, n - 1);
    if (lists_gone() && p == kListPivot)
        p += dir != 0 ? dir : p > pivot_ ? 1 : -1;
    if (p == pivot_)
        return;
    if (!scratch_.px) {
        set_pivot(p);
        fade_.show(now);
        return;
    }
    bool ready = motion_.prepared(pane_stamp());
    land();
    panes_[pivot_].reset_presses();
    if (!ready)
        leave(now);
    else
        from_thumb_ = thumb(now);
    if (dir == 0)
        dir = loop_dir(shown_of(pivot_), shown_of(p), chrome_.pivots());
    tiles_.leave(&panes_[pivot_]);
    panes_[pivot_].scroll().land();
    pivot_ = p;
    fade_.show(now);
    chrome_.switch_to(shown_of(p), now, dir);
    motion_.begin(now, dir);
    dirty_ = true;
}

void Hub::leave(int64_t now)
{
    Canvas sc(motion_.out());
    Rect area = content_area();
    sc.set_clip(area);
    fonts_.begin_frame(-1);
    draw_content(sc, now, false, false);
    fonts_.begin_frame(kGlyphCap);
    keep_leave(now);
}

void Hub::keep_leave(int64_t now)
{
    from_pivot_ = pivot_;
    from_thumb_ = thumb(now);
    motion_.prepare(pane_stamp());
}

void Hub::pivot_prepare(int64_t now)
{
    if (scratch_.px && !motion_.active(now) && !motion_.prepared(pane_stamp())) {
        panes_[pivot_].cut_rings(now);
        leave(now);
    }
}

bool Hub::pane_covers() const { return !hub_status_shown() && panes_[pivot_].model() && !scan_shown(); }

uint64_t Hub::pane_art()
{
    ListView& pane = panes_[pivot_];
    uint64_t h = 0;
    if (!pane_covers())
        return h;
    pane.settle_view(false);
    for (int r = pane.first_drawn(), last = pane.last_visible(); r <= last; r++)
        h = stamp_mix({h, row_art_stamp(r)});
    return h;
}

uint64_t Hub::pane_base() const
{
    const ListView& pane = panes_[pivot_];
    return stamp_mix({pane.gen(), (uint64_t)pivot_, (uint64_t)pane.offset(), (uint64_t)scheme_gen(),
                      (uint64_t)hub_status_shown(), (uint64_t)scan_shown()});
}

uint64_t Hub::pane_stamp()
{
    uint64_t art = pane_art();
    return stamp_mix({pane_base(), art});
}

void Hub::land(bool kept)
{
    motion_.end();
    chrome_.land();
    dirty_ = dirty_ || !kept;
}

void Hub::pivot_band(int64_t now)
{
    Rect area = content_area();
    ListView& pane = panes_[pivot_];
    const bool covers = pane_covers();
    if (covers)
        pane.settle_view(false);
    Rect band = motion_.in_band(area, now, pane_base(), pane,
                                [&](int row) { return covers ? row_art_stamp(row) : 0; });
    if (!band.empty()) {
        Canvas sc(motion_.in());
        sc.set_clip(band);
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

void Hub::draw_motion(Canvas& c, int64_t now)
{
    pivot_band(now);
    Rect area = content_area();
    Rect keep = c.clip();
    c.set_clip(area.intersect(keep));
    Rect rs[PivotMotion::kRows];
    int n = pivot_rows(now, rs, PivotMotion::kRows);
    motion_.compose(c, area, rs, n, now, pivot_ground());
    c.set_clip(keep);
}

int Hub::pivot_rows(int64_t now, Rect* out, int cap) const
{
    int n = 0;
    auto put = [&](Rect r) {
        if (n < cap)
            out[n++] = r;
    };
    Rect area = content_area();
    int shown = motion_.entering(now) ? pivot_ : from_pivot_;
    const ListView& pane = panes_[shown];
    if (pane.model() && pane.model()->count())
        motion_.rows(area, tok::page_contentTop, pane, pane.offset(), pane.first_drawn(), pane.last_visible(), put);
    else if (hub_status_shown() || !line(shown).empty())
        motion_.rows(area, tok::page_contentTop, pane, 0, 0, 0, put);
    return n;
}

Thumb Hub::pivot_tick(int64_t now)
{
    retry_ = false;
    pivot_band(now);
    thumb_ = thumb(now);
    drawn_off_ = panes_[pivot_].offset();
    drawn_at_ = now;
    dirty_ = (!motion_.take_serve() && dirty_) || retry_;
    return thumb_;
}

uint64_t Hub::pane_version()
{
    const ListView& pane = panes_[pivot_];
    uint64_t h = stamp_mix({pane_stamp(), (uint64_t)(int64_t)pane.focus_row(), (uint64_t)(int64_t)pane.focus_col(),
                            (uint64_t)(uintptr_t)hits_.get(), (uint64_t)ready_, (uint64_t)scan_shown(),
                            (uint64_t)fault_});
    return stamp_text(stamp_text(h, status_), line(pivot_));
}


Thumb Hub::thumb(int64_t now)
{
    const ListView& pane = panes_[pivot_];
    Thumb t = hub_status_shown() || scan_shown() ? Thumb{} : thumb_of(pane);
    fade_.track(t, pane.moving(), now);
    return motion_.thumb(from_thumb_, t.faded(fade_.at(now)), now);
}

void Hub::render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered)
{
    bool was = retry_;
    retry_ = false;
    c.set_clip(kScreen);
    page_ground(c, kScreen, ui_scheme());
    if (!bare && !chrome_.draw(c, fonts_, now))
        retry_ = true;
    c.set_clip(kScreen);
    bool moving = motion_.active(now) || chrome_.repaints(now);
    if (motion_.active(now) && !rest_)
        draw_motion(c, now);
    else
        draw_content(c, now, hide_focus, covered);
    if (twin_) {
        retry_ = was;
        return;
    }
    thumb_ = thumb(now);
    PageInk ink(c, InkRole::Plane, kPgScroll);
    draw_thumb(c, thumb_);
    drawn_off_ = panes_[pivot_].offset();
    drawn_at_ = now;
    dirty_ = retry_ || moving;
}

Rect Hub::update(Canvas& c, int64_t now)
{
    ListView& pane = panes_[pivot_];
    bool stale = scan_stale(now);
    bool grew = pane.model() && !scan_shown() && pane.settle_view();
    bool content = grew || pane.animating(now) || pane.animating(drawn_at_) || retry_ || pane.offset() != drawn_off_ ||
                   stale;
    rows_drew_ = false;
    if (dirty_) {
        render(c, now, 0, false);
        rows_rest(now);
        return kScreen;
    }
    Thumb t = thumb(now);
    if (!content && t == thumb_)
        return {};
    Rect body{0, px(clip_top()) - px(tok::focus_border), kPortraitW, px(content_bottom())};
    rows_owed_.clear();
    rows_drew_ = content && !grew && !grid_pivot(pivot_) && !retry_ && !stale && !pane.moving() && !pane.ring_down() &&
                 pane.offset() == drawn_off_;
    pane.owe_rows(rows_drawn_, body, rows_owed_, now);
    if (!rows_drew_)
        rows_owed_.assign(1, content ? body : thumb_column(t, thumb_));
    else if (t != thumb_)
        held_add(rows_owed_, thumb_column(t, thumb_));
    retry_ = false;
    Rect keep = c.clip(), area{};
    for (const Rect& r : rows_owed_) {
        c.set_clip(r.intersect(keep));
        draw_content(c, now, false, false);
        draw_thumb(c, t);
        area = area.unite(r);
    }
    c.set_clip(keep);
    thumb_ = t;
    drawn_at_ = now;
    drawn_off_ = pane.offset();
    return area;
}

bool Hub::rest_busy(int64_t now)
{
    const ListView& pane = panes_[pivot_];
    return motion_.active(now) || pane.scroll().moving() || pane.dragging();
}

void Hub::press_rows(int64_t now, HeldRows& out) const
{
    Rect body{0, px(clip_top()) - px(tok::focus_border), kPortraitW, px(content_bottom())};
    HeldRows drawn = rows_drawn_;
    panes_[pivot_].owe_rows(drawn, body, out, now);
}

Rect Hub::thumbs_rect(int row, bool cut)
{
    ListView& pane = panes_[pivot_];
    Row& r = pane.slot(row);
    Rect u{};
    if (!thumbs_row(r, grid_pivot(pivot_)))
        return u;
    int y = row_thumbs_top(r, pane.row_px(row));
    each_row_thumb(r, [&](uint32_t, int x, int side) { u = u.unite(Rect{x, y, x + side, y + side}); });
    return cut ? u.intersect(content_area()) : u;
}

void Hub::draw_thumbs(Canvas& c, int row, int ox, int oy, bool cut)
{
    ListView& pane = panes_[pivot_];
    Row& r = pane.slot(row);
    if (!thumbs_row(r, grid_pivot(pivot_)))
        return;
    Rect a = content_area(), keep = c.clip();
    if (cut)
        c.set_clip(Rect{a.x0 + ox, a.y0 + oy, a.x1 + ox, a.y1 + oy}.intersect(keep));
    int y = row_thumbs_top(r, pane.row_px(row)) + oy;
    each_row_thumb(r, [&](uint32_t album, int x, int side) {
        if (const Image* img = album != hidden_ ? tiles_.peek(album, side) : nullptr)
            draw_art_tile(c, img, Rect{x + ox, y, x + ox + side, y + side}, 0, {});
    });
    c.set_clip(keep);
}

bool Hub::cell_glow(int row, int col, bool focused, fx level, GlowRec& g)
{
    ListView& pane = panes_[pivot_];
    int n = pane.model() ? pane.model()->count() : 0;
    if (!grid_row(row, grid_pivot(pivot_)) || row < pane.first_visible() || row >= n || col < 0)
        return false;
    const Row& r = pane.slot(row);
    if (col >= r.ncells)
        return false;
    const Cell& cell = r.cells[col];
    Scope scope(Fit::Std, "hub.grid");
    int x = px(pane.cell_x[(size_t)col]), top = pane.row_px(row), tile = std_px(kGrid.tile);
    Rect t{x, top, x + tile, top + tile}, area = content_area();
    Rect clip = top >= area.y0 ? Rect{0, area.y0 - px(tok::focus_border), kPortraitW, px(content_bottom())} : area;
    if (cell.letter) {
        g = {t, 0, px(focused ? tok::letterTileBorderFocused : tok::letterTileBorder), level, clip};
        return true;
    }
    if (cell.album == hidden_)
        return false;
    bool art = grid_art(cell, true);
    const Image* img = art ? tiles_.peek(cell.album, tile) : nullptr;
    g = tile_glow(img, art && tiles_.album_cover(cell.album, tile) == CoverTile::None, t, level);
    g.clip = clip;
    return true;
}

void Hub::glow_holes(std::vector<Rect>& out)
{
    out.clear();
    ListView& pane = panes_[pivot_];
    int n = pane.model() && !scan_shown() ? pane.model()->count() : 0;
    if (!grid_pivot(pivot_) || n <= 0)
        return;
    Scope scope(Fit::Std, "hub.grid");
    int tile = std_px(kGrid.tile);
    for (int r = pane.first_visible(); r <= pane.last_visible(); r++) {
        if (!grid_row(r, true))
            continue;
        const Row& row = pane.slot(r);
        int top = pane.row_px(r);
        for (int i = 0; i < row.ncells; i++) {
            const Cell& cell = row.cells[i];
            int x = px(pane.cell_x[(size_t)i]);
            if (!cell.letter && cell.album != hidden_ && grid_art(cell, true) && tiles_.peek(cell.album, tile))
                out.push_back(Rect{x, top, x + tile, top + tile});
        }
    }
}

Rect Hub::focus_box(int row, int col)
{
    ListView& pane = panes_[pivot_];
    int n = pane.model() ? pane.model()->count() : 0;
    if (row < 0 || row >= n || query_row(row))
        return {};
    const Row& r = pane.slot(row);
    int top = pane.row_px(row);
    if (grid_row(row, grid_pivot(pivot_))) {
        if (col < 0 || col >= r.ncells)
            return {};
        Scope scope(Fit::Std, "hub.grid");
        int x = px(pane.cell_x[(size_t)col]), tile = std_px(kGrid.tile);
        Rect t{x, top, x + tile, top + tile};
        Rect cap{x, t.y1, t.x1, t.y1 + px(tok::tileCaptionBand)};
        return r.cells[col].letter ? t : t.grow(px(tok::focus_border)).unite(cap);
    }
    if (r.kind == Row::Divider)
        return divider_tile(fonts_, r, top);
    if (r.kind != Row::Item || !r.ring)
        return {};
    RingAt at = list_ring_at(r, top, true);
    int s = px(tok::ringStrokeFocused), h = at.d / 2 + s + 1;
    return Rect{at.cx - h, at.cy - h, at.cx + h + 1, at.cy + h + 1}.intersect(
        Rect{0, top, kPortraitW, pane.row_px(row + 1)});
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

uint32_t Hub::animating_why(int64_t now) const
{
    const ListView& pane = panes_[pivot_];
    return (uint32_t)dirty_ | (uint32_t)retry_ << 1 | (uint32_t)motion_.active(now) << 2 |
           (uint32_t)chrome_.moving(now) << 3 | (uint32_t)pane.scroll().moving() << 4 |
           (uint32_t)pane.focus_moving(now) << 5 | (uint32_t)pane.focus_moving(drawn_at_) << 6 |
           (uint32_t)(pane.press_stale(now) || pane.press_stale(drawn_at_)) << 7 | (uint32_t)pane.dragging() << 8;
}

bool Hub::idle(int64_t now) const
{
    const ListView& pane = panes_[pivot_];
    return !pane.moving() && !pane.animating(now) && !pane.pressed() && !touch_content_ && !motion_.active(now) &&
           !chrome_.moving(now);
}

bool Hub::in_motion(int64_t now) const
{
    const ListView& pane = panes_[pivot_];
    return pane.moving() || pane.animating(now) || pane.animating(drawn_at_) || pane.glow_moving(now) ||
           motion_.active(now) || chrome_.moving(now);
}

bool Hub::still(int64_t now) const
{
    const ListView& pane = panes_[pivot_];
    return !pane.moving() && !pane.animating(now) && !pane.glow_live(now) && !motion_.active(now) &&
           !chrome_.moving(now);
}

bool Hub::rows_only(int64_t now, bool slid) const
{
    const ListView& pane = panes_[pivot_];
    return !retry_ && (slid || !pane.moving()) && !motion_.active(now) && !chrome_.moving(now);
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

int Hub::section_of(int row) const
{
    const SectionModel* m = models_[pivot_].get();
    int sec = m && row >= 0 && row < m->count() ? m->section_at(row, 0) : -1;
    return sec >= 0 && m->has(sec) ? sec : -1;
}

bool Hub::selection(std::vector<uint32_t>& tracks, uint32_t& start) const
{
    const ListView& pane = panes_[pivot_];
    const SectionModel* m = models_[pivot_].get();
    return m && m->count() && m->tracks(pane.focus_row(), pane.focus_col(), tracks, start);
}

bool Hub::new_list_row(int row) const
{
    if (set_ != HubSet::Music || pivot_ != kListPivot)
        return false;
    auto* m = static_cast<const ListsModel*>(models_[kListPivot].get());
    return m && row == m->rows.new_row();
}

const Playlist* Hub::focused_list() const
{
    if (set_ != HubSet::Music || pivot_ != kListPivot)
        return nullptr;
    auto* m = static_cast<const ListsModel*>(models_[kListPivot].get());
    return m ? m->rows.list(panes_[kListPivot].focus_row()) : nullptr;
}

const UnreadList* Hub::focused_unread() const
{
    if (set_ != HubSet::Music || pivot_ != kListPivot)
        return nullptr;
    auto* m = static_cast<const ListsModel*>(models_[kListPivot].get());
    return m ? m->rows.unread(panes_[kListPivot].focus_row()) : nullptr;
}

bool Hub::pressed_item() const
{
    const ListView& pane = panes_[pivot_];
    const SectionModel* m = models_[pivot_].get();
    return touch_content_ && !scan_shown() && pane.pressed_row() >= 0 && !on_label(pane.pressed_row()) &&
           !query_row(pane.pressed_row()) && m && !m->is_letter(pane.focus_row(), pane.focus_col());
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

bool Hub::opens(Kind& k, uint32_t& index) const
{
    if (target(k, index) && (k == Kind::Artist || k == Kind::Album))
        return true;
    const ListView& pane = panes_[pivot_];
    const SectionModel* m = models_[pivot_].get();
    for (int row = pane.first_visible(); m && m->count() && row >= 0 && row <= pane.last_visible(); row++)
        if (m->item(row, 0, k, index) && (k == Kind::Artist || k == Kind::Album))
            return true;
    return false;
}

bool Hub::grid_tile(Rect& r, uint32_t& album, fx& press, int64_t now)
{
    Kind k;
    if (!grid_pivot(pivot_) || !target(k, album) || k != Kind::Album)
        return false;
    ListView& pane = panes_[pivot_];
    int row = pane.focus_row(), col = pane.focus_col();
    if (col < 0 || col >= (int)pane.cell_x.size())
        return false;
    int x = px(pane.cell_x[col]), top = pane.row_px(row);
    int tile = std_px(kGrid.tile);
    r = Rect{x, top, x + tile, top + tile};
    press = kOne;
    (void)now;
    return true;
}

void Hub::prewarm(int64_t now)
{
    const SectionModel* m = models_[album_pivot()].get();
    const ListView& pane = panes_[album_pivot()];
    if (!m || !m->count())
        return;
    int tile = std_px(kGrid.tile), rank = 0, cols = (int)pane.cell_x.size();
    for (int r = pane.first_visible(); r <= pane.last_visible(); r++)
        for (int c = 0; c < cols; c++) {
            Kind k;
            uint32_t album = kNone;
            if (m->item(r, c, k, album) && k == Kind::Album)
                tiles_.ask(album, tile, rank++);
        }
    tiles_.keep(&pane, pane_name(album_pivot()), now, pane.offset(), true);
}

int Hub::jump_span(int section, pos64& start, pos64& to)
{
    SectionModel* m = models_[pivot_].get();
    int row = m ? m->row_of(section) : -1;
    if (row < 0)
        return -1;
    ListView& pane = panes_[pivot_];
    const Scroll& s = pane.scroll();
    to = std::clamp<pos64>(pane.row_top(row) - tok::motion_jumpScrollRest, 0, s.limit());
    pos64 cut = tok::motion_jumpScrollCut;
    start = s.pos();
    if (to - start > cut)
        start = to - cut;
    else if (start - to > cut)
        start = to + cut;
    return row;
}

void Hub::jump(int section, int64_t now)
{
    pos64 start = 0, to = 0;
    int row = jump_span(section, start, to);
    if (row < 0)
        return;
    ListView& pane = panes_[pivot_];
    pane.set_focus(row, models_[pivot_]->col_of(section), now, false);
    Scroll& s = pane.scroll();
    if (start != s.pos())
        s.set(start);
    pane.scroll_to(now, to, row, tok::motion_jumpScroll >> kFxBits, Curve::Decel);
    dirty_ = true;
}

void Hub::warm_jump(int section, std::vector<WarmText>& out)
{
    pos64 start = 0, to = 0;
    if (jump_span(section, start, to) < 0)
        return;
    ListView& pane = panes_[pivot_];
    int a0 = pane.first_at(start - pane.above()), a1 = pane.last_at(start);
    warm_rows(pivot_, a0, a1, out);
    if (to > start)
        warm_rows(pivot_, a1 + 1, pane.last_at(to), out);
    else
        warm_rows(pivot_, pane.first_at(to - pane.above()), a0 - 1, out);
}

bool Hub::pad(PadKey k, int64_t now)
{
    int d = k == PadKey::Down || k == PadKey::Right ? 1 : -1;
    bool vert = k == PadKey::Up || k == PadKey::Down;
    if (!vert && k != PadKey::Left && k != PadKey::Right)
        return false;
    const SectionModel* m = scan_shown() ? nullptr : models_[pivot_].get();
    if (motion_.active(now) || !m || !m->count())
        return true;
    ListView& pane = panes_[pivot_];
    auto letter = [&] { return m->is_letter(pane.focus_row(), pane.focus_col()); };
    if (grid_pivot(pivot_)) {
        bool moved = vert ? pane.move_row(d, now) : pane.move_col(d, now);
        if (moved && letter() && !pane.move_col(vert ? 1 : d, now))
            pane.move_col(vert ? -1 : -d, now);
        return true;
    }
    if (!vert)
        return true;
    int r = pane.focus_row(), t = r + d;
    while (t >= 0 && t < m->count() && m->is_letter(t, 0))
        t += d;
    if (t >= 0 && t < m->count())
        pane.move_row(t - r, now);
    else if (d < 0)
        pane.scroll_to(now, 0, 0, tok::motion_scroll >> kFxBits, Curve::EaseIn);
    if (pivot_ == kFolderPivot && skip_label(now))
        pane.scroll_to(now, 0, 0, tok::motion_scroll >> kFxBits, Curve::EaseIn);
    return true;
}

Hub::Act Hub::event(const Event& e, int64_t now)
{
    if (motion_.lands(e, now))
        land(motion_.kept());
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
            pane.scroll_to(now, 0, 0, tok::motion_scroll >> kFxBits, Curve::EaseIn);
        return Act::None;
    case Ev::KnobSelect:
        if (m && on_query())
            return Act::Query;
        if (m && m->count() && m->is_letter(pane.focus_row(), pane.focus_col()))
            return Act::Jump;
        return m && m->count() ? Act::Select : Act::None;
    case Ev::TouchDown:
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_content_ = e.y >= tok::page_contentTop && !scan_shown();
        if (touch_content_) {
            pane.press(e.x, e.y, e.ms, now);
            if (on_label(pane.pressed_row()))
                pane.unpress_focus(now);
        }
        return Act::None;
    case Ev::TouchMove:
        if (touch_content_)
            pane.move_touch(e.x, e.y, e.ms, now);
        return Act::None;
    case Ev::TouchUp: {
        fx x0 = touch_x_, y0 = touch_y_;
        touch_x_ = touch_y_ = INT32_MIN / 2;
        if (touch_content_) {
            touch_content_ = false;
            int r = -1, c = 0;
            if (on_label(pane.pressed_row())) {
                pane.cancel();
                return Act::None;
            }
            if (!pane.release(e.x, e.y, e.ms, now, r, c) || !m)
                return Act::None;
            if (query_row(r))
                return Act::Query;
            if (m->is_letter(r, c))
                return Act::Jump;
            bool ring = m->collection() && pane.slot(r).ring;
            return ring && pane.ring_down() ? Act::Ring : Act::Select;
        }
        int64_t dx = e.x - x0, dy = e.y - y0;
        int64_t slop = std_u(tok::touchSlop);
        if (dx * dx + dy * dy > slop * slop)
            return Act::None;
        int pv = chrome_.pivot_hit(x0, y0);
        if (pv >= 0) {
            pv = pivot_at(pv);
            if (pv == pivot_)
                to_top(now);
            else
                switch_pivot(pv, now, 1);
            return Act::None;
        }
        if (chrome_.header_hit(x0, y0))
            return Act::Back;
        return Act::None;
    }
    default:
        return Act::None;
    }
}

}
