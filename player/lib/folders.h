#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "index.h"

namespace fd {

enum class PlayThrough : uint8_t { Off, Folders, Albums, Playlist, Library };

struct FolderDir {
    uint32_t name, parent;
    uint32_t child, children;
    uint32_t first, total, own;
    uint8_t section;
};

class Folders {
public:
    static std::shared_ptr<const Folders> build(const Snapshot& s, const std::string& paths_file);

    uint64_t stamp() const { return stamp_; }
    uint32_t count() const { return (uint32_t)dirs_.size(); }
    const FolderDir& dir(uint32_t d) const { return dirs_[d]; }
    std::string_view names() const { return {names_.data(), names_.size()}; }
    const char* name(uint32_t d) const { return names_.data() + dirs_[d].name; }
    uint32_t own_track(uint32_t d, uint32_t k) const
    {
        const FolderDir& x = dirs_[d];
        return tracks_[x.first + x.total - x.own + k];
    }
    uint32_t track_at(uint32_t d, uint32_t k) const { return tracks_[dirs_[d].first + k]; }
    std::vector<uint32_t> tracks(uint32_t d) const;
    std::string path(uint32_t d) const;
    uint32_t find(const std::string& dir) const;
    uint32_t next(uint32_t d) const;
    size_t bytes() const;

private:
    Folders() = default;

    uint64_t stamp_ = 0;
    std::vector<FolderDir> dirs_;
    std::vector<char> names_;
    std::vector<uint32_t> tracks_;
};

bool folder_less(const char* a, const char* b);
bool folder_order(const char* a, const char* b);

}
