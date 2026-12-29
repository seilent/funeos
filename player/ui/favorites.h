#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include "../lib/m3u.h"
#include "../lib/playlists.h"
#include "pledit.h"

namespace fd {

class ArtService;
class ChgLog;
class Persist;
struct ListIn;
struct ListMoved;
struct TakeLook;

class Favorites {
public:
    void attach(Persist* p, const std::string& root, const std::string& data_dir,
                const std::string& source = kFavoritesFile, const std::string& name = "favorites");
    void set_log(ChgLog* l) { log_ = l; }
    void set_gap(const M3uMoves* m) { d_.set_gap(m); }
    void set_aside(std::function<void(std::function<void()> work, std::function<void()> then)> f)
    {
        aside_ = std::move(f);
    }
    void attach_card(const std::string& dir)
    {
        data_ = dir;
        waits_.clear();
        moved_.reset();
        again();
    }
    void forget()
    {
        owed_.clear();
        sent_.clear();
        moved_.reset();
    }
    void park() { parked_ = true; }
    std::string file() const { return root_ + "/" + d_.list.source; }
    std::string bare_file() const { return data_ + "/chglog." + d_.list.name + ".bare"; }
    void reread(ArtService* art);
    void retry();
    uint32_t fold_passes() const { return d_.fold_passes(); }
    void finish();
    bool matching() const { return match_due_; }
    void reload();
    void loaded(int status, const std::vector<uint8_t>& raw, unsigned left);
    void set_library(std::shared_ptr<const Snapshot> s, std::vector<std::string> not_read = {},
                     std::shared_ptr<const KeyTable> keys = nullptr);
    bool ready() const { return ready_ && waiting_ == 0; }
    bool editable() const { return ready() && !parked_; }
    bool failed() const { return failed_ && waiting_ == 0; }
    bool unreadable() const { return failed_; }
    bool links_owed() const { return !owed_.empty() && !failed_; }
    bool has(uint32_t track) const;
    long set(uint32_t track, bool on, LogBy by);
    bool drop(const std::vector<uint32_t>& tracks, LogBy by);
    bool clear(LogBy by);
    bool add(const std::vector<uint32_t>& tracks, int& added, LogBy by);
    long remove_row(size_t row, uint32_t track, LogBy by);
    long move_row(size_t row, uint32_t track, int d, LogBy by);
    long move_to(size_t row, uint32_t track, size_t to, LogBy by);
    uint32_t relink(const std::vector<M3uMove>& moved, bool fold, LogBy by, uint32_t& refused);
    ListTook take_rows(const std::shared_ptr<ListIn>& in, Favorites& other, std::string& why);
    int bring_back(const Favorites& other);
    void enter();
    const Playlist& list() const { return d_.list; }
    uint32_t rev() const { return rev_; }
    size_t bytes() const { return m3u_size(d_.doc); }
    size_t add_bytes(const std::vector<uint32_t>& tracks) const;
    void set_card(const std::string& id, uint32_t gen) { waits_.set_card(id, gen); }
    bool poll(const std::string& card_id, uint32_t card_gen, bool holding, bool at_rest, bool card_ok);
    bool take_lost() { return waits_.take_lost() != ListLoss::None; }
    bool pending() const { return waits_.pending(); }
    bool wake(bool drain) const { return waits_.wake(drain); }
    ListWaits& waits() { return waits_; }

private:
    struct Owed {
        std::vector<M3uMove> moved;
        bool fold = false;
        LogBy by = LogBy::Unit;
        std::vector<uint32_t> crcs;
    };

    void resolve();
    void match_aside(std::vector<M3uItem> items);
    void match_landed(const ListDoc& d);
    void index();
    uint64_t save(LogBy by, const std::shared_ptr<ListIn>& in = nullptr, bool same = false,
                  const std::shared_ptr<TakeLook>& beat = nullptr);
    int link(const std::vector<M3uMove>& moved, bool fold);
    void again();
    std::function<bool()> mark_first() const;
    void drop_rows(const std::shared_ptr<TakeLook>& beat);
    void put_doc(M3u doc, const std::shared_ptr<TakeLook>& beat = nullptr);
    bool owe(const std::vector<M3uMove>& moved, bool fold, LogBy by);

    Persist* persist_ = nullptr;
    ChgLog* log_ = nullptr;
    ArtService* art_ = nullptr;
    std::string root_, data_;
    std::shared_ptr<const Snapshot> snap_;
    std::shared_ptr<const KeyTable> keys_;
    std::vector<std::string> not_read_;
    ListDoc d_;
    std::function<void(std::function<void()>, std::function<void()>)> aside_;
    std::shared_ptr<std::atomic<uint32_t>> match_seq_ = std::make_shared<std::atomic<uint32_t>>(0);
    bool match_due_ = false;
    std::vector<uint32_t> sorted_;
    std::shared_ptr<ListLog> logged_ = std::make_shared<ListLog>();
    ListWaits waits_;
    std::vector<Owed> owed_, sent_;
    std::shared_ptr<const ListMoved> moved_;
    std::shared_ptr<std::atomic<bool>> marked_;
    bool ready_ = false, failed_ = false, adopted_ = false, replayed_ = false, stuck_ = false, parked_ = false;
    bool there_ = false, bare_ = false, entered_ = false;
    int waiting_ = 0;
    uint32_t rev_ = 1;
};

enum class Heart : uint8_t { None, Favorite, Disliked };

inline Heart next_heart(Heart h)
{
    return h == Heart::None ? Heart::Favorite : h == Heart::Favorite ? Heart::Disliked : Heart::None;
}

class Hearts {
public:
    void attach(Favorites* favs, Favorites* dislikes)
    {
        favs_ = favs;
        dislikes_ = dislikes;
    }
    Heart of(uint32_t track) const;
    bool moving(uint32_t track) const;
    void finish();
    long set(uint32_t track, Heart to, LogBy by);
    bool ready() const { return favs_ && favs_->ready() && dislikes_->ready(); }
    uint32_t rev() const { return favs_ ? favs_->rev() + dislikes_->rev() : 0; }
    void set_library(std::shared_ptr<const Snapshot> s, const std::vector<std::string>& not_read,
                     const std::shared_ptr<const KeyTable>& keys);
    void attach_card(const std::string& dir);
    void set_card(const std::string& id, uint32_t gen);
    void poll(const std::string& card_id, uint32_t card_gen, bool holding, bool at_rest, bool card_ok);
    bool take_lost();
    bool pending() const { return favs_ && (favs_->pending() || dislikes_->pending()); }
    bool wake(bool drain) const { return favs_ && (favs_->wake(drain) || dislikes_->wake(drain)); }
    bool due() const
    {
        return favs_ && favs_->editable() && dislikes_->editable() && snap_ && !pending() && !favs_->matching() &&
               !dislikes_->matching() &&
               (!moving_.empty() || seen_ != rev());
    }
    void settle(bool can_write, LogBy by);

private:
    Favorites* favs_ = nullptr;
    Favorites* dislikes_ = nullptr;
    std::shared_ptr<const Snapshot> snap_;
    std::vector<uint64_t> moving_;
    bool stuck_ = false;
    uint32_t seen_ = 0;
};

}
