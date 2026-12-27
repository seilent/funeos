#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace fd {

constexpr const char* kShelfFile = "shelf.bin";
constexpr size_t kShelfCap = 4096;

enum class ShelfState : uint8_t { New, Ok, Slow, Refused, Count };

struct ShelfRow {
    std::string path, title, creator, lang;
    int64_t size = 0, mtime = 0;
    uint64_t hash = 0, art = 0;
    ShelfState state = ShelfState::New;
    uint8_t part = 0, why = 0, mode = 0, dir = 0;
    bool ran = false, again = false;
};

constexpr uint32_t kShelfAlbum = 0x80000000u;

constexpr bool shelf_album(uint32_t a) { return a != 0xFFFFFFFFu && (a & kShelfAlbum); }

struct ShelfBook {
    std::string path, title, creator, sort;
    uint64_t key = 0, art = 0;
    int64_t size = 0, mtime = 0;
    uint8_t section = 0, why = 0;
    ShelfState state = ShelfState::New;
};

struct ShelfList {
    std::vector<ShelfBook> books;

    const ShelfBook* of(uint32_t album) const
    {
        size_t i = album & ~kShelfAlbum;
        return shelf_album(album) && i < books.size() ? &books[i] : nullptr;
    }
    uint32_t find(uint64_t key) const
    {
        for (size_t i = 0; i < books.size(); i++)
            if (books[i].key == key)
                return kShelfAlbum | (uint32_t)i;
        return 0xFFFFFFFFu;
    }
};

struct BookGrid {
    std::shared_ptr<const ShelfList> shelf;
    std::vector<uint32_t> ids;
    std::vector<uint8_t> sections;
};

inline std::string shelf_sub(const ShelfBook& b) { return b.creator.empty() ? "EPUB" : "EPUB, " + b.creator; }

struct BookToc {
    struct Row {
        uint32_t at = 0, len = 0;
        bool operator==(const Row& o) const { return at == o.at && len == o.len; }
    };
    uint64_t key = 0;
    std::string pool;
    std::vector<Row> rows;

    bool operator==(const BookToc& o) const { return key == o.key && pool == o.pool && rows == o.rows; }
    std::string label(size_t i, bool upper = false) const
    {
        const Row& r = rows[i];
        return r.len ? pool.substr(r.at, r.len) : (upper ? "Chapter " : "chapter ") + std::to_string(i + 1);
    }
};

struct TocPages {
    uint64_t key = 0;
    std::vector<uint32_t> at;

    std::string text(size_t i) const { return i < at.size() && at[i] ? std::to_string(at[i]) : std::string(); }
};

enum class ShelfGot : uint8_t { Done, Run, Room, Stopped, Off };
enum class ShelfStop : uint8_t { Go, End, Quit };

class ShelfParser {
public:
    virtual ~ShelfParser() {}
    virtual const char* rules() const = 0;
    virtual ShelfGot read(const std::string& path, ShelfRow& row, const std::function<ShelfStop()>& stop) = 0;
};

std::vector<uint8_t> shelf_bytes(const std::vector<ShelfRow>& rows, const std::string& rules);
std::string shelf_name(const ShelfRow& r);
bool load_shelf(const std::string& dir, const std::string& rules, std::vector<ShelfRow>& out);

}
