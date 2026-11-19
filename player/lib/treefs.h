#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fd {

enum class TreeErr : uint8_t { Ok, Gone, Keep, Fail, Ours };

struct TreeRes {
    TreeErr cls = TreeErr::Ok;
    int err = 0;
};

TreeErr tree_class(int errno_value);

constexpr uint8_t kEntDir = 0, kEntFile = 1, kEntOther = 2;

struct TreeEnt {
    std::string name;
    uint8_t kind = kEntOther;
    int64_t mtime = 0, size = 0;
    TreeRes res{};
};

class TreeFs {
public:
    virtual ~TreeFs() = default;
    virtual TreeRes root(const std::string& path) const = 0;
    virtual TreeRes list(const std::string& dir, std::vector<TreeEnt>& out) const = 0;
    virtual TreeRes open(const std::string& path, int& fd) const = 0;
    virtual TreeRes read(const std::string& path, std::vector<uint8_t>& out, size_t cap) const = 0;
};

}
