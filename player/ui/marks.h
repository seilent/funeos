#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "../lib/library.h"

namespace fd {

class Persist;

enum class Kind : uint8_t { Song, Album, Artist };

struct Pin {
    Kind kind;
    uint64_t key;
    bool operator==(const Pin& o) const { return kind == o.kind && key == o.key; }
};

uint64_t artist_key(const Snapshot& s, uint32_t artist);
uint64_t mark_key(const Snapshot& s, Kind k, uint32_t index);

class Marks {
public:
    void attach(Persist* p, const std::string& dir);
    void attach_card(const std::string& dir);
    void load();
    void played(uint64_t track_id);
    bool pinned(Kind k, uint64_t key) const;
    void pin(Kind k, uint64_t key, bool on);
    void move_albums(const AlbumMoves& moves);
    void clear();
    const std::vector<uint64_t>& history() const { return history_; }
    const std::vector<Pin>& pins() const { return pins_; }
    uint32_t rev() const { return rev_; }

private:
    void save_history();
    void save_pins();

    Persist* persist_ = nullptr;
    std::string dir_;
    std::vector<uint64_t> history_;
    std::vector<Pin> pins_;
    uint32_t rev_ = 1;
};

}
