#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "../audio/src/stretch.h"
#include "../lib/library.h"

namespace fd {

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

class Marks {
public:
    void attach(Persist* p, const std::string& dir);
    void attach_card(const std::string& dir);
    void load();
    void played(uint64_t track_id);
    bool pinned(Kind k, uint64_t key) const;
    void pin(Kind k, uint64_t key, bool on);
    void pin_book(uint64_t key, uint64_t name, bool on);
    void repin_books(const Snapshot& s, size_t cap);
    void move_albums(const AlbumMoves& moves);
    void move_ids(const IdMoves& moves);
    void rekey_books(const Snapshot& s, const Snapshot* was = nullptr, const std::vector<std::string>& not_read = {});
    const BookSpot* book(uint64_t key) const;
    void set_book(BookSpot b, uint32_t save);
    const std::vector<BookSpot>& books() const { return books_; }
    uint32_t books_save() const { return books_save_; }
    uint8_t kept_repeat() const { return books_repeat_; }
    void set_kept_repeat(uint8_t r, uint32_t save);
    bool books_read_only() const { return books_ro_; }
    bool books_unread() const { return books_unread_; }
    void clear();
    int32_t lyric_offset(uint64_t id) const;
    bool set_lyric_offset(uint64_t id, int32_t ms, bool save = true);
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

    Persist* persist_ = nullptr;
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
};

}
