#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "../lib/m3u.h"
#include "../lib/playlists.h"
#include "pledit.h"

namespace fd {

class ArtService;
class ChgLog;
class Persist;

class Favorites {
public:
    void attach(Persist* p, const std::string& root, const std::string& data_dir);
    void set_log(ChgLog* l) { log_ = l; }
    void attach_card(const std::string& dir)
    {
        data_ = dir;
        waits_.clear();
    }
    std::string file() const { return root_ + "/" + kFavoritesFile; }
    void reread(ArtService* art);
    void retry() { reread(art_); }
    uint32_t fold_passes() const { return d_.fold_passes(); }
    void reload();
    void loaded(int status, const std::vector<uint8_t>& raw, unsigned left);
    void set_library(std::shared_ptr<const Snapshot> s, std::vector<std::string> not_read = {});
    bool ready() const { return ready_ && waiting_ == 0; }
    bool failed() const { return failed_ && waiting_ == 0; }
    bool unreadable() const { return failed_; }
    bool has(uint32_t track) const;
    long toggle(uint32_t track, bool& on, LogBy by);
    bool add(const std::vector<uint32_t>& tracks, int& added, LogBy by);
    long remove_row(size_t row, uint32_t track, LogBy by);
    long move_row(size_t row, uint32_t track, int d, LogBy by);
    long move_to(size_t row, uint32_t track, size_t to, LogBy by);
    const Playlist& list() const { return d_.list; }
    uint32_t rev() const { return rev_; }
    size_t bytes() const { return m3u_size(d_.doc); }
    size_t add_bytes(const std::vector<uint32_t>& tracks) const;
    void set_card(const std::string& id, uint32_t gen) { waits_.set_card(id, gen); }
    void poll(const std::string& card_id, uint32_t card_gen, bool holding, bool at_rest, bool card_ok);
    bool pending() const { return waits_.pending(); }
    bool wake(bool drain) const { return waits_.wake(drain); }
    ListWaits& waits() { return waits_; }

private:
    void resolve();
    void index();
    uint64_t save(LogBy by);

    Persist* persist_ = nullptr;
    ChgLog* log_ = nullptr;
    ArtService* art_ = nullptr;
    std::string root_, data_;
    std::shared_ptr<const Snapshot> snap_;
    std::vector<std::string> not_read_;
    ListDoc d_;
    std::vector<uint32_t> sorted_;
    std::shared_ptr<ListLog> logged_ = std::make_shared<ListLog>();
    ListWaits waits_;
    bool ready_ = false, failed_ = false, adopted_ = false;
    int waiting_ = 0;
    uint32_t rev_ = 1;
};

}
