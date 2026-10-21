#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../lib/playlists.h"

namespace fd {

class Persist;

class PlaylistEdits {
public:
    void attach(Persist* p, const std::string& root, const std::string& data_dir);
    void attach_card(const std::string& dir);
    void set_library(std::shared_ptr<const Snapshot> s);
    void reread();
    uint32_t rev() const { return rev_; }
    std::shared_ptr<const PlaylistSet> merge(const std::shared_ptr<const PlaylistSet>& scanned) const;
    bool open(const std::string& source) { return load(source) != nullptr; }
    int add(const std::string& source, const std::vector<uint32_t>& tracks);
    int create(const PlaylistSet* shown, const std::vector<uint32_t>& tracks, std::string& name);
    bool remove_row(const std::string& source, size_t row, uint32_t track);
    long move_row(const std::string& source, size_t row, uint32_t track, int d);
    bool drop(const std::string& source);

private:
    struct Edit {
        ListDoc d;
        bool adopted = false, gone = false;
    };
    void init(Edit& e, const std::string& source) const;
    Edit* load(const std::string& source);
    bool fill(Edit& e);
    void save(Edit& e);

    Persist* persist_ = nullptr;
    std::string root_, data_;
    std::shared_ptr<const Snapshot> snap_;
    std::map<std::string, Edit> edits_;
    uint32_t rev_ = 1;
};

}
