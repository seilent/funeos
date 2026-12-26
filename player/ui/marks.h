#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../audio/src/stretch.h"
#include "../lib/library.h"

namespace fd {

class ChgLog;
class Persist;

enum class Kind : uint8_t { Song, Album, Artist };

constexpr uint8_t kBookFinished = 1;
constexpr uint8_t kBookPinned = 2;
constexpr size_t kBooksCap = 4096;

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

struct Pin {
    Kind kind;
    uint64_t key;
    bool operator==(const Pin& o) const { return kind == o.kind && key == o.key; }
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
    void set_log(ChgLog* l) { log_ = l; }
    void set_card_root(const std::string& root) { root_ = root; }
    void set_library(std::shared_ptr<const Snapshot> s)
    {
        snap_ = std::move(s);
        maybe_finds();
    }
    void poll();
    void set_synced(LogKind kind, bool on);
    void load();
    void played(uint64_t track_id);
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
    void rekey_books(const Snapshot& s, const Snapshot* was = nullptr, const std::vector<std::string>& not_read = {});
    const BookSpot* book(uint64_t key) const;
    void set_book(BookSpot b, uint32_t save, LogBy by = LogBy::Unit);
    const std::vector<BookSpot>& books() const { return books_; }
    uint32_t books_save() const { return books_save_; }
    uint8_t kept_repeat() const { return books_repeat_; }
    void set_kept_repeat(uint8_t r, uint32_t save);
    bool books_read_only() const { return books_ro_; }
    bool books_unread() const { return books_unread_; }
    void clear();
    int32_t lyric_offset(uint64_t id) const;
    bool set_lyric_offset(uint64_t id, int32_t ms, bool save = true, LogBy by = LogBy::Unit);
    const std::string& through() const { return through_; }
    void set_through(const std::string& source);
    void flush();
    bool offsets_dirty() const { return off_dirty_; }
    uint32_t offsets_rev() const { return off_rev_; }
    const std::vector<std::pair<uint64_t, int32_t>>& offsets() const { return offsets_; }
    const std::vector<uint64_t>& history() const { return history_; }
    const std::vector<Pin>& pins() const { return pins_; }
    uint32_t rev() const { return rev_; }

private:
    void save_history();
    void save_pins();
    void save_offsets();
    void save_through();
    void load_books();
    void save_books();
    BookSpot* find_book(uint64_t key);
    std::vector<uint8_t> pins_bytes() const;
    std::vector<uint8_t> offsets_bytes() const;
    std::vector<uint8_t> books_bytes() const;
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
    void marks_finds();
    void log_pin(Kind k, uint64_t key, bool on, LogBy by = LogBy::Unit);
    void log_offset(uint64_t id, int32_t ms, LogBy by = LogBy::Unit);
    void log_book(const BookSpot& b, LogBy by = LogBy::Unit);
    void log_played(uint64_t id);

    Persist* persist_ = nullptr;
    ChgLog* log_ = nullptr;
    std::shared_ptr<const Snapshot> snap_;
    std::string root_;
    bool card_keep_[3] = {true, true, true};
    uint64_t card_ = 0;
    uint32_t card_gen_ = 0, finds_at_ = 0;
    bool unit_only_ = false, finds_due_ = false, finds_wait_ = false;
    bool unit_ok_[3] = {}, reading_ = false, replaying_ = false;
    std::vector<std::function<void()>> verbs_;
    std::shared_ptr<CardBox> box_ = std::make_shared<CardBox>();
    std::shared_ptr<std::atomic<int>> finds_ran_;
    bool sync_books_ = false, sync_history_ = false;
    std::string dir_;
    std::vector<uint64_t> history_;
    std::vector<Pin> pins_;
    std::vector<std::pair<uint64_t, int32_t>> offsets_;
    std::string through_;
    std::vector<BookSpot> books_;
    uint32_t rev_ = 1, off_rev_ = 1, books_save_ = 0;
    uint8_t books_repeat_ = 0;
    uint64_t rekey_seen_ = 0;
    bool off_dirty_ = false, books_ro_ = false, books_unread_ = false;
    std::vector<std::pair<uint64_t, LogBy>> off_owed_;
};

}
