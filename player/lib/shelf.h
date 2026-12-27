#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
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
    bool ran = false;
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
bool load_shelf(const std::string& dir, const std::string& rules, std::vector<ShelfRow>& out);

}
