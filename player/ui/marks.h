#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../audio/src/stretch.h"
#include "../lib/library.h"

namespace fd {

class ChgLog;
class Persist;
struct MarkIn;
struct MarksIn;

enum class Kind : uint8_t { Song, Album, Artist };

constexpr uint8_t kBookFinished = 1;
constexpr uint8_t kBookPinned = 2;
constexpr size_t kBooksCap = 4096;
constexpr const char* const kMarkOldFiles[] = {"pins.bin", "lyroff.bin", "books.bin", "reads.bin"};

struct BookSpot {
    uint64_t key = 0, name = 0, path = 0, size = 0;
    int64_t mtime = 0;
    uint64_t base = 0;
    uint32_t file_ms = 0, book_ms = 0;
    uint16_t speed = fa::kStretchUnity;
    uint8_t flags = 0;
    int64_t paused = 0;
    uint32_t seq = 0;
};

struct TextSpot {
    uint64_t key = 0, path = 0, size = 0;
    int64_t mtime = 0;
    uint32_t spine = 0, src = 0;
    uint8_t flags = 0;
    int64_t read = 0;
    uint32_t seq = 0;
};

struct Pin {
    Kind kind;
    uint64_t key;
    bool operator==(const Pin& o) const { return kind == o.kind && key == o.key; }
};

struct MarkSet {
    bool unit = false;
    std::vector<uint64_t> history;
    std::vector<Pin> pins;
    std::vector<std::pair<uint64_t, int32_t>> offsets;
    std::string through;
    std::vector<BookSpot> books;
    std::vector<TextSpot> reads;
    std::unordered_map<uint64_t, uint32_t> order;
    uint32_t save = 0;
    uint8_t repeat = 0;
    bool off_dirty = false, books_ro = false, books_unread = false, reads_ro = false, ro[3] = {};
    uint64_t rekey_seen = 0;
};

uint64_t artist_key(const Snapshot& s, uint32_t artist);
uint32_t artist_of_key(const Snapshot& s, const AlbumArtistList* l, uint64_t key);
uint64_t mark_key(const Snapshot& s, Kind k, uint32_t index);
uint64_t book_name(const Snapshot& s, uint32_t album);
std::string mark_name(const Snapshot& s, Kind k, uint64_t key);
std::string book_value(const Snapshot& s, const BookSpot& b, uint32_t album = kNone);

class Marks {
public:
    void attach(Persist* p, const std::string& dir);
    void attach_card(const std::string& dir);
    static void files_ahead(const std::string& dir);
    void set_log(ChgLog* l) { log_ = l; }
    void set_card_root(const std::string& root) { root_ = root; }
    void set_unit(const std::string& dir, const std::string& cards);
    void set_library(std::shared_ptr<const Snapshot> s);
    bool unnamed() const;
    void card_named();
    void poll();
    void set_synced(LogKind kind, bool on);
    void load();
    void played(uint64_t track_id);
    void counted(uint64_t track_id);
    void forget(uint64_t track_id);
    void clear_history();
    bool pinned(Kind k, uint64_t key) const;
    void pin(Kind k, uint64_t key, bool on, LogBy by = LogBy::Unit);
    void drop_pin(Kind k, uint64_t key);
    void pin_book(uint64_t key, uint64_t name, bool on, LogBy by = LogBy::Unit);
    bool books_owed() const;
    void repin_books(const Snapshot& s, size_t cap, const std::vector<Pin>& dormant = {});
    void move_albums(const AlbumMoves& moves, const Snapshot& s);
    void move_ids(const IdMoves& moves);
    void move_unit(const IdMoves& ids, const AlbumMoves& albums, const AlbumMoves& card_albums, const Snapshot& area);
    void rekey_books(const Snapshot& s, const Snapshot* was = nullptr, const std::vector<std::string>& not_read = {});
    void rekey_unit(const Snapshot& s, const Snapshot* was, const std::vector<std::string>& not_read);
    static constexpr int kInCard = 1, kInUnit = 2;
    int pin_in(Kind k, uint64_t key) const;
    const BookSpot* book(uint64_t key) const;
    void set_book(BookSpot b, uint32_t save, LogBy by = LogBy::Unit);
    const TextSpot* text_spot(uint64_t key, bool unit) const;
    void set_text_spot(TextSpot t, bool unit, const std::string& path);
    bool take(const std::shared_ptr<MarksIn>& in, size_t cap, std::string& why);
    bool bring_back(const std::string& from, bool unit, size_t cap, uint32_t& n);
    bool settled() const { return !reading_; }
    const std::string& folder(bool unit) const { return unit ? unit_dir_ : dir_; }
    uint32_t books_save() const { return std::max(cs_.save, us_.save); }
    uint8_t kept_repeat() const { return home().repeat; }
    void set_kept_repeat(uint8_t r, uint32_t save);
    bool books_unread(uint64_t key) const;
    void clear();
    int32_t lyric_offset(uint64_t id) const;
    bool set_lyric_offset(uint64_t id, int32_t ms, bool save = true, LogBy by = LogBy::Unit);
    const std::string& through() const { return home().through; }
    void set_through(const std::string& source);
    void flush();
    uint32_t offsets_rev() const { return off_rev_; }
    const std::vector<uint64_t>& history() const { return two() ? history_ : cs_.history; }
    const std::vector<uint64_t>& plays() const { return plays_; }
    uint32_t plays_rev() const { return plays_rev_; }
    const std::vector<Pin>& pins() const { return two() ? pins_ : cs_.pins; }
    uint32_t rev() const { return rev_; }

private:
    struct Wrote {
        std::string path;
        uint64_t size = 0;
        uint32_t crc = 0;
    };
    struct Put;
    struct Taking;
    struct Was;
    bool back(const Was& w);
    std::vector<Wrote> save_taken(const Was& w);
    bool two() const { return !unit_dir_.empty(); }
    bool lone() const { return two() && dir_.empty(); }
    const MarkSet& home() const { return lone() ? us_ : cs_; }
    MarkSet& set_of(bool unit) { return unit && two() ? us_ : cs_; }
    const std::string& dir_at(const MarkSet& s) const { return s.unit ? unit_dir_ : dir_; }
    uint32_t area_at() const;
    int song_in(uint64_t id) const;
    int where(Kind k, uint64_t key) const;
    void number(MarkSet& s, uint8_t kind, uint64_t key);
    void renumber(MarkSet& s, uint8_t kind, uint64_t from, uint64_t to);
    void join_history();
    void join_pins();
    void join_offsets();
    void load_unit();
    void load_order();
    void save_order();
    Wrote save_history(MarkSet& s);
    void load_plays();
    void save_plays();
    void move_plays(const IdMoves& moves);
    Wrote save_pins(MarkSet& s);
    Wrote save_offsets(MarkSet& s);
    void save_through();
    void load_books(MarkSet& s);
    Wrote save_books(MarkSet& s);
    void load_reads(MarkSet& s);
    Wrote save_reads(const MarkSet& s);
    Wrote write(const std::string& path, std::vector<uint8_t> b);
    static bool there(const Wrote& w);
    std::string root_at(bool unit) const;
    void put_spot(MarkSet& s, const BookSpot& b);
    void put_text(MarkSet& s, TextSpot t);
    const char* take_pin(Taking& t, const MarkIn& m, const std::vector<uint32_t>& albums);
    const char* take_offset(Taking& t, const MarkIn& m);
    const char* take_book(Taking& t, const MarkIn& m, const std::vector<uint32_t>& albums);
    const char* take_text(Taking& t, const MarkIn& m);
    void take_history(Taking& t);
    static void later(ChgLog& log, const MarksIn& in, std::unordered_set<uint64_t>& out);
    bool edit_pin(MarkSet& s, Kind k, uint64_t key, bool on);
    bool pin_card(Kind k, uint64_t key, bool on, LogBy by);
    void edit_offset(MarkSet& s, uint64_t id, int32_t ms);
    void offset_card(uint64_t id, int32_t ms);
    void set_in(MarkSet& s, BookSpot b, uint32_t save, LogBy by);
    void flag_book(MarkSet& s, uint64_t key, uint64_t name, bool on, LogBy by);
    bool move_albums(MarkSet& set, const AlbumMoves& moves, const Snapshot& s);
    void move_ids(MarkSet& set, const IdMoves& moves);
    void rekey(MarkSet& set, const Snapshot& s, const Snapshot* was, const std::vector<std::string>& not_read);
    std::vector<uint8_t> pins_bytes() const;
    std::vector<uint8_t> offsets_bytes(const MarkSet& s) const;
    std::vector<uint8_t> books_bytes(const MarkSet& s) const;
    struct CardRead {
        uint64_t card = 0;
        uint32_t gen = 0;
        bool ro = false, has[3] = {};
        int got[3] = {};
        uint32_t crc[3] = {};
        std::vector<uint8_t> bytes[3];
        std::vector<BookSpot> books;
        uint32_t save = 0;
        uint8_t repeat = 0, books_at = 0;
    };
    struct CardBox {
        std::mutex mu;
        std::shared_ptr<CardRead> read;
    };

    void card_put(size_t i, const std::vector<uint8_t>& b);
    void merge_card();
    void merge_apply(const CardRead& r);
    void maybe_finds();
    void maybe_finds(bool unit);
    void marks_finds(bool unit);
    uint64_t log_of(bool unit) const;
    void catch_up(const MarkSet& set, LogKind kind);
    void log_pin(bool unit, Kind k, uint64_t key, bool on, LogBy by = LogBy::Unit);
    void log_offset(bool unit, uint64_t id, int32_t ms, LogBy by = LogBy::Unit);
    void log_book(bool unit, const BookSpot& b, LogBy by = LogBy::Unit);
    void log_text(bool unit, const TextSpot& t, const std::string& path);
    void log_texts(bool unit, std::vector<TextSpot> reads);
    void log_played(uint64_t id);

    Persist* persist_ = nullptr;
    ChgLog* log_ = nullptr;
    std::shared_ptr<const Snapshot> snap_;
    std::string root_;
    bool card_keep_[3] = {true, true, true};
    uint64_t card_ = 0;
    uint32_t card_gen_ = 0, named_ = 0;
    bool unit_only_ = false;
    bool unit_ok_[3] = {}, unit_bad_[2] = {}, reading_ = false, replaying_ = false;
    std::vector<std::function<void()>> verbs_;
    std::shared_ptr<CardBox> box_ = std::make_shared<CardBox>();
    struct Finds {
        bool due = false, wait = false;
        uint64_t id = 0;
        uint32_t at = 0;
        std::shared_ptr<std::atomic<int>> ran;
    };
    Finds finds_[2];
    bool sync_books_ = false, sync_history_ = false;
    std::string dir_;
    std::string unit_dir_;
    MarkSet cs_, us_;
    std::vector<uint64_t> history_, plays_;
    uint32_t plays_rev_ = 0;
    std::vector<Pin> pins_;
    std::vector<std::pair<uint64_t, int32_t>> offsets_;
    uint32_t rev_ = 1, off_rev_ = 1, seq_ = 0, touch_ = 0;
    mutable const Snapshot* area_of_ = nullptr;
    mutable uint32_t area_at_ = 0;
    struct OffsetOwed {
        uint64_t id;
        LogBy by;
        int in;
    };
    std::vector<OffsetOwed> off_owed_;
};

}
