#pragma once
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../core/monocond.h"
#include "../core/plat.h"
#include "folders.h"
#include "artkeys.h"
#include "cards.h"
#include "index.h"
#include "logseam.h"
#include "persist.h"
#include "playlists.h"
#include "scan.h"
#include "search.h"
#include "section.h"
#include "shelf.h"
#include "sizeword.h"

namespace fd {

constexpr uint32_t kJoinMax = 40000;

uint64_t album_key(const Snapshot& s, uint32_t album);
bool album_area(const Snapshot& s, uint32_t album);
std::vector<uint32_t> newest_albums(const Snapshot& s, const std::string& dir, size_t n);
std::vector<std::string> old_track_artists(const Snapshot& s, uint32_t track);
std::vector<uint64_t> keep_keys(const Snapshot& s);
ArtistKeys artist_keys(const Snapshot& s);

struct Genre {
    uint32_t name, count;
    uint8_t section;
};

std::vector<Genre> genres(const Snapshot& s);
std::vector<uint32_t> genre_tracks(const Snapshot& s, uint32_t name);
std::vector<uint32_t> artist_albums(const Snapshot& s, uint32_t artist);

struct GenreList {
    std::weak_ptr<const Snapshot> snap;
    std::vector<Genre> rows;
    std::vector<std::vector<uint32_t>> albums;
    std::unordered_map<uint32_t, size_t> of;
};

std::shared_ptr<const GenreList> genre_list(const std::shared_ptr<const Snapshot>& s);

std::shared_ptr<const BookGrid> book_grid(const Snapshot& s, std::shared_ptr<const ShelfList> shelf);

constexpr uint32_t kVariousRow = kNone - 1;

struct AlbumArtistList {
    std::weak_ptr<const Snapshot> snap;
    std::vector<uint32_t> rows, first, albums, pos, head_first, heads;
    std::shared_ptr<const SectionRows> table;
    uint32_t various = kNone;
    uint8_t various_section = 0;

    bool of(const std::shared_ptr<const Snapshot>& s) const { return s && snap.lock() == s; }
    uint32_t at(uint32_t row) const { return row == kVariousRow ? various : row < pos.size() ? pos[row] : kNone; }
    bool has(uint32_t row) const { return at(row) != kNone; }
};

std::shared_ptr<const AlbumArtistList> album_artist_list(const std::shared_ptr<const Snapshot>& s);
const char* artist_name(const Snapshot& s, uint32_t artist);
std::vector<uint32_t> artist_albums(const Snapshot& s, const AlbumArtistList* l, uint32_t artist);
std::vector<uint32_t> artist_songs(const Snapshot& s, const AlbumArtistList* l, uint32_t artist);
std::vector<uint32_t> album_heads(const AlbumArtistList& l, uint32_t album);
bool artist_row(const Snapshot& s, const AlbumArtistList* l, uint32_t artist);
std::shared_ptr<const SectionRows> song_rows(const Snapshot& s);
std::shared_ptr<const SectionRows> album_rows(const Snapshot& s);
std::shared_ptr<const SectionRows> artist_rows(const Snapshot& s, const AlbumArtistList* l);

struct KeyTable {
    std::weak_ptr<const Snapshot> snap;
    std::vector<uint64_t> albums, keys;
    std::vector<uint32_t> ids, books;
    std::shared_ptr<const GenreList> genres;
    std::shared_ptr<const SectionRows> song_rows, album_rows, artist_rows;

    bool of(const std::shared_ptr<const Snapshot>& s) const { return s && snap.lock() == s; }
    std::pair<const uint32_t*, const uint32_t*> tracks(uint64_t id) const
    {
        auto r = std::equal_range(keys.begin(), keys.end(), id);
        return {ids.data() + (r.first - keys.begin()), ids.data() + (r.second - keys.begin())};
    }
    uint32_t track(uint64_t id) const;
    bool book(uint32_t track) const { return std::binary_search(books.begin(), books.end(), track); }
};

std::shared_ptr<KeyTable> key_table(const std::shared_ptr<const Snapshot>& s);
void list_tables(KeyTable& k, const std::shared_ptr<const Snapshot>& s, const AlbumArtistList* l);

LogDiff scan_diff(const ScanOptions& so, ScanStats& st, const std::vector<ShelfRow>& epubs);

class GenreCache {
public:
    std::shared_ptr<const GenreList> get(const std::shared_ptr<const Snapshot>& s);
    void set(std::shared_ptr<const GenreList> l) { list_ = std::move(l); }
    std::shared_ptr<const GenreList> peek(const std::shared_ptr<const Snapshot>& s) const
    {
        return s && list_ && list_->snap.lock() == s ? list_ : nullptr;
    }

private:
    std::shared_ptr<const GenreList> list_;
};
std::vector<std::string> track_info(const Snapshot& s, uint32_t track, std::string& path, int* genre_row = nullptr,
                                    std::vector<std::string>* keys = nullptr);

struct CardReq {
    bool present = false;
    CardId id;
};

struct CardView {
    uint32_t gen = 0, latest = 0;
    std::string dir;
    bool scanned = false, adopted = false, indexed = false;
    uint64_t area = 0, moves = 0;
    bool ids = false;
};

struct AreaNews {
    IdMoves ids;
    AlbumMoves albums, card_albums;
    std::shared_ptr<const Snapshot> area;
    bool scanned = false;
    std::vector<std::string> not_read;
};

enum class MountOutcome : uint8_t { None, Index };
enum class CardAnswer : uint8_t { Pending, Yes, No };

struct MountSeq {
    uint32_t gen = 0, want = 0, done = 0;
    MountOutcome outcome = MountOutcome::None;
    CardAnswer answer = CardAnswer::Pending;
    bool scan_open = false, unread = false;
    ScanStatus scan_end = ScanStatus::Done;
    CardPin card;
};

struct IdsPass;

class Library {
public:
    ~Library();
    bool start(const ScanOptions& o, Persist* persist, bool scan_now, bool cards = false);
    void set_area(const ScanOptions& a);
    void area_logged(uint64_t id);
    void stop();
    uint32_t rescan(bool confirm = false, bool retry = false);
    void moves_applied(const std::string& dir, uint64_t stamp);
    uint32_t rescan_sourceless();
    uint32_t rebuild();
    void card_writable(bool on);
    void finish_tags(bool area);
    void rescan_paths(const std::vector<std::string>& paths, const std::vector<LogBy>& by = {});
    uint32_t requested() const;
    uint32_t scan_done() const;
    ScanStatus scan_status() const;
    bool scan_ok() const;
    uint32_t scan_not_read() const;
    uint32_t scan_fails() const;
    ScanFault scan_fault() const;
    uint32_t scan_raw_faults() const;
    std::string scan_card() const;
    void hold(bool on);
    void card(const CardReq& r);
    void mounted(const std::string& names);
    void formatted(const CardId& c);
    uint32_t card_gen() const;
    MountSeq mount_seq() const;
    CardStore& store() { return store_; }
    const std::string& card_data_dir() const { return dir_; }
    bool held() const { return holding_.load() && ack_.load() == gen_.load(); }
    pid_t tid() const { return tid_.load(); }
    bool cpu_clock(clockid_t& id);
    void boot_nice(int nice);
    void boot_hold(bool on);
    bool booted() const { return booted_.load(std::memory_order_acquire); }
    int event_fd() const { return plat::wake_fd(efd_); }
    std::shared_ptr<const Snapshot> take(std::vector<uint32_t>* newest = nullptr,
                                         std::shared_ptr<const Folders>* folders = nullptr,
                                         AlbumMoves* moves = nullptr,
                                         std::shared_ptr<const SearchIndex>* search = nullptr,
                                         CardView* card = nullptr, IdMoves* ids = nullptr,
                                         std::vector<std::string>* not_read = nullptr,
                                         std::shared_ptr<const KeyTable>* keys = nullptr,
                                         std::shared_ptr<const AlbumArtistList>* artists = nullptr);
    void set_artists(bool on);
    void set_books(bool on);
    std::shared_ptr<const PlaylistSet> take_playlists();
    std::shared_ptr<const std::vector<std::string>> take_eq_files();
    std::shared_ptr<const ShelfList> take_shelf();
    std::function<void(std::shared_ptr<const ShelfList>)> on_shelf;
    void shelf_again(const std::vector<uint64_t>& arts);
    bool take_done(ArtistKeys& out);
    std::shared_ptr<const Snapshot> take_area();
    bool take_area_news(AreaNews& out);
    bool scanning() const { return scanning_.load() || hashing_.load() || area_scanning_.load(); }
    bool tagging() const;
    bool join_over() const { return join_over_.load(); }
    int found() const { return found_.load(); }
    ScanStats last() const;
    std::function<CardPin(const std::string&, const CardId&, std::function<void(const CardPin&)>)> card_pin;
    LogSeam log_seam;
    std::function<void()> on_scanned;
    std::function<bool(const std::function<bool()>& stop)> before_area;
    std::function<void(bool area, const std::function<bool()>& stop)> before_scan;
    ShelfParser* shelf_parser = nullptr;
    std::function<bool(bool area)> shelf_keeps;
    std::function<void(std::string_view)> on_names;
    std::function<void(const std::string& dir)> on_card;
    std::function<void(uint64_t, std::shared_ptr<const Snapshot>, TagMoves)> tag_moved;

private:
    void run();
    std::shared_ptr<const Snapshot> switch_to(const CardReq& r, uint32_t gen);
    void mount_card(const std::string& names, uint32_t gen, std::shared_ptr<const Snapshot>& cur);
    bool publish(const std::shared_ptr<const Snapshot>& s, uint32_t gen, bool adopted, bool indexed);
    std::string ahead_dir_;
    bool ahead_ = false;
    std::shared_ptr<const Snapshot> view_of(const std::shared_ptr<const Snapshot>& card);
    const std::string& view_dir(const std::shared_ptr<const Snapshot>& s) const;
    void area_scan(const std::shared_ptr<const Snapshot>& card, uint32_t gen, ScanOptions so,
                   std::shared_ptr<const LogHint> hint, bool remode);
    void join_job(const std::shared_ptr<const Snapshot>& card, uint32_t gen);
    bool tags_ready() const;
    void tags_job(bool area, uint32_t gen);
    void tell_tags(uint32_t gen, const std::shared_ptr<const Snapshot>& s, TagMoves tags, bool area = false);
    void join_of(const Snapshot& card);
    void hand_moves();
    void load_moves(uint64_t stamp, uint32_t gen);
    void save_moves(uint64_t was, uint64_t stamp, const AlbumMoves& albums, const IdMoves& ids);
    std::vector<std::string> all_not_read() const;
    void publish_lists(PlaylistSet set, uint32_t gen, const std::shared_ptr<const Snapshot>& view, bool area = false);
    bool store_lists(bool area, uint64_t stamp, PlaylistSet& out) const;
    bool view_lists(const std::shared_ptr<const Snapshot>& s, PlaylistSet& out);
    void join_lists(const Snapshot& s, PlaylistSet& out);
    void hand_lists(PlaylistSet set, uint32_t gen);
    void relist(const std::shared_ptr<const Snapshot>& card, uint32_t gen);
    void publish_eq(std::vector<std::string> files, uint32_t gen);
    void shelf_load(bool area);
    void shelf_watch(ScanOptions& so, bool area, uint32_t gen);
    bool shelf_merge(bool area, uint32_t gen, const ScanOptions& so, ScanStats& st);
    bool shelf_save(bool area, bool wait);
    void shelf_publish(uint32_t gen);
    ShelfRow* shelf_next(bool area);
    void shelf_read(bool area, uint32_t gen);
    void publish_index(const std::shared_ptr<const Snapshot>& s);
    std::shared_ptr<const Snapshot> first_ids(const std::shared_ptr<const Snapshot>& s, bool& left);
    std::shared_ptr<const Snapshot> keep_ids(const Snapshot& s, IdsPass p, bool last);
    void art_ids(std::shared_ptr<const Snapshot>& cur, uint32_t gen);
    bool publish_ids(const std::shared_ptr<const Snapshot>& ids, uint32_t gen);
    std::shared_ptr<const AlbumArtistList> artists_for(const std::shared_ptr<const Snapshot>& s);
    void publish_artists(const std::shared_ptr<const Snapshot>& s);
    void boot_done();
    void boot_gate(const char* at);

    ScanOptions o_;
    Persist* persist_ = nullptr;
    std::thread th_;
    mutable std::mutex mu_;
    MonoCond cv_;
    std::shared_ptr<const Snapshot> ready_;
    std::vector<uint32_t> newest_;
    std::shared_ptr<const Folders> folders_;
    std::shared_ptr<const KeyTable> keys_;
    std::shared_ptr<const SearchIndex> search_;
    std::shared_ptr<const AlbumArtistList> artists_;
    AlbumMoves moves_, held_moves_;
    IdMoves id_moves_, held_ids_;
    AlbumMoves file_moves_;
    IdMoves file_ids_;
    std::string file_dir_;
    uint64_t file_stamp_ = 0, file_seq_ = 0;
    std::vector<std::string> not_read_, last_not_read_, area_not_read_;
    std::vector<uint32_t> last_held_;
    std::shared_ptr<const PlaylistSet> lists_, found_lists_[2], joined_lists_;
    std::shared_ptr<const std::vector<std::string>> eq_;
    ScanStats last_;
    ArtistKeys done_;
    std::vector<uint64_t> based_;
    std::string based_dir_;
    bool done_ready_ = false;
    void want(bool confirm);
    uint32_t ask();
    void close_asks(ScanStatus s, bool ok);
    void fault(ScanFault& at, ScanFault f);
    static bool mark_id(const std::string& path, std::string& id);
    static bool lent_mark(const std::string& mark, std::string& id);
    static void drop_mark(const std::string& mark, const std::string& seen);

    bool quit_ = false, want_ = false, held_ = false, full_ = false, confirm_ = false, reparse_ = false;
    bool artists_on_ = true, artists_want_ = false, remode_ = false, retry_ = false;
    uint32_t raw_fails_ = 0;
    BadFiles bad_;
    uint32_t rebuilding_ = 0;
    std::vector<std::string> touched_;
    LogHint touched_by_, area_by_;
    uint64_t area_log_ = 0;
    bool sourceless_ = false, area_sourceless_ = false;
    bool cards_ = false, card_want_ = false, mount_want_ = false, touching_ = false, scan_ok_ = true;
    bool tags_want_ = false, tags_area_ = false, tagging_ = false;
    CardReq req_;
    std::string names_;
    std::vector<CardId> formatted_;
    uint32_t card_gen_ = 0, lists_gen_ = 0, eq_gen_ = 0, shelf_gen_ = 0, asked_ = 0, answered_ = 0, not_read_n_ = 0, fails_ = 0;
    uint32_t raw_faults_ = 0;
    std::string raw_card_;
    ScanStatus answer_ = ScanStatus::Done;
    ScanFault card_fault_ = ScanFault::None, area_fault_ = ScanFault::None, join_fault_ = ScanFault::None;
    bool answer_ok_ = true;
    CardView ready_card_;
    MountSeq mseq_;
    struct Shelf {
        std::vector<ShelfRow> rows;
        std::string dir;
        bool kept = false, due = false;
        uint32_t unsaved = 0, ok = 0, refused = 0, failed = 0;
        uint64_t seq = 0;
    };
    Shelf shelf_[2];
    std::shared_ptr<const ShelfList> shelf_list_;
    int64_t shelf_at_ = 0, shelf_gap_ = 0;
    std::vector<uint64_t> shelf_lost_;
    void shelf_lost();
    bool shelving_ = false, shelf_off_ = false;
    CardStore store_;
    std::string dir_;
    CardId id_;
    ScanOptions area_o_;
    std::shared_ptr<const Snapshot> area_, join_;
    std::string join_root_, join_dir_, join_src_;
    uint64_t join_card_stamp_ = 0, join_area_stamp_ = 0, taken_stamp_ = 0;
    TagMoves area_tags_;
    uint32_t join_base_ = 0;
    std::atomic<bool> join_due_{false};
    std::atomic<bool> join_over_{false};
    bool area_on_ = false, area_want_ = false, area_full_ = false, view_whole_ = true, card_scanned_ = false;
    bool area_known_ = false, area_reparse_ = false, area_remode_ = false, lists_due_ = false;
    std::shared_ptr<const Snapshot> area_done_;
    AreaNews area_news_;
    bool area_news_due_ = false, card_read_ = false;
    std::vector<std::string> area_touched_;
    std::atomic<bool> area_cancel_{false};
    std::atomic<bool> area_scanning_{false};
    std::atomic<bool> cancel_{false};
    std::atomic<bool> scanning_{false};
    std::atomic<bool> hashing_{false};
    std::atomic<int> found_{0};
    std::atomic<bool> holding_{false};
    std::atomic<uint32_t> gen_{0}, ack_{0};
    std::atomic<pid_t> tid_{0};
    std::mutex boot_mu_;
    std::condition_variable boot_cv_;
    bool boot_ = true, boot_hold_ = false;
    std::atomic<bool> booted_{false};
    int boot_nice_ = 0;
    plat::WakeFd efd_ = plat::kNoWake;
};

}
