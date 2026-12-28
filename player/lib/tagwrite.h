#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "tags.h"

namespace fd {

enum TagEdit : uint16_t {
    kEditTitle = 1,
    kEditArtist = 2,
    kEditAlbum = 4,
    kEditAlbumArtist = 8,
    kEditGenre = 16,
    kEditDate = 32,
    kEditTrack = 64,
    kEditDisc = 128,
    kEditAll = 255
};

enum class TagResult : uint8_t { Ok, Same, NoPlace, Unread };

struct TagPiece {
    bool copy = false;
    uint64_t off = 0, len = 0;
    std::vector<uint8_t> bytes;
};

struct TagRange {
    uint64_t at = 0, len = 0;
};

struct TagWrite {
    std::vector<TagPiece> pieces;
    std::vector<TagRange> ranges;
    uint64_t size = 0;
    bool moves = false;
};

RawTags tag_clean(const RawTags& in);
uint16_t tag_changes(const RawTags& now, const RawTags& want);
TagResult tag_write(int fd, uint64_t size, Format f, const RawTags& want, uint16_t set, bool drop_artist_id,
                    TagWrite& out);
bool tag_bytes(int fd, uint64_t size, const TagWrite& w, uint64_t off, void* dst, size_t n);
bool tag_holds(int fd, uint64_t size, Format f, const TagWrite& w, const RawTags& want, bool drop_artist_id);

}
