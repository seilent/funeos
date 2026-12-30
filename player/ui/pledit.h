#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "../lib/logseam.h"
#include "../lib/playlists.h"

namespace fd {

class ChgLog;
class Persist;
struct ListIn;
struct ListMoved;
struct TakeLook;

struct ListLog {
    std::mutex mu;
    std::vector<std::string> rows;
    uint32_t queued = 0;
};

void list_logged(ListLog& st, std::vector<std::string> rows);
void log_list(Persist* p, ChgLog* log, const std::string& path, const std::string& list, std::shared_ptr<ListLog> st,
              std::vector<std::string> now, bool gone, LogBy by, const std::string& from = "", uint32_t crc = 0,
              uint64_t size = 0, std::shared_ptr<ListIn> in = nullptr, std::shared_ptr<TakeLook> beat = nullptr,
              std::shared_ptr<const ListMoved> moved = nullptr);
void list_finds(Persist* p, ChgLog* log, const std::string& path, const std::string& list, std::shared_ptr<ListLog> st,
                const std::string& bare = "");
size_t list_add_bytes(const ListDoc& d, const Snapshot& s, const std::vector<uint32_t>& tracks, bool top, bool unique);

struct ListWait {
    struct Errno {
        std::mutex mu;
        int err = 0;
    };
    uint64_t seq = 0;
    std::string source, card;
    uint32_t gen = 0;
    bool carded = false;
    std::shared_ptr<Errno> drop;
};

enum class ListLoss : uint8_t { None, Save, Delete };
enum class ListTook : uint8_t { Later, No, Yes };

class ListWaits {
public:
    void set_card(const std::string& id, uint32_t gen);
    void clear();
    void add(uint64_t seq, const std::string& source, std::shared_ptr<ListWait::Errno> drop = nullptr);
    std::vector<std::string> poll(Persist* p, const std::string& card, uint32_t gen, bool holding, bool ready,
                                  bool area = false);
    bool pending() const { return !waits_.empty() || !failed_.empty(); }
    bool wake(bool drain) const;
    bool waiting(const std::string& source) const;
    void rekey(const std::string& from, const std::string& to);
    ListLoss take_lost() { return std::exchange(lost_, ListLoss::None); }
    bool lost_area() const { return lost_area_; }
    void set_hook(std::function<void()> f) { hook_ = std::move(f); }

private:
    std::vector<ListWait> waits_;
    std::function<void()> hook_;
    std::set<std::string> failed_;
    std::string card_;
    uint32_t gen_ = 0;
    bool carded_ = false, lost_area_ = false;
    ListLoss lost_ = ListLoss::None;
};

struct PlRenamed {
    std::string from, to, name;
    bool ok = false, quiet = false;
};

class PlaylistEdits {
public:
    void attach(Persist* p, const std::string& root, const std::string& data_dir);
    void attach_card(const std::string& dir);
    void set_log(ChgLog* l) { log_ = l; }
    void set_gap(const M3uMoves* m) { gap_ = m; }
    void set_library(std::shared_ptr<const Snapshot> s, std::vector<std::string> not_read = {},
                     std::shared_ptr<const KeyTable> keys = nullptr);
    void reread();
    void leave();
    uint32_t relink(const std::vector<M3uMove>& moved, bool fold, LogBy by, uint32_t& refused,
                    const std::map<std::string, uint32_t>& wrote);
    void forget(const std::string& source);
    std::vector<std::string> held() const;
    uint32_t rev() const { return rev_; }
    std::shared_ptr<const PlaylistSet> merge(const std::shared_ptr<const PlaylistSet>& scanned);
    bool open(const std::string& source) { return load(source) != nullptr; }
    const Playlist* list(const std::string& source);
    size_t bytes(const std::string& source);
    size_t add_bytes(const std::string& source, const std::vector<uint32_t>& tracks);
    int add(const std::string& source, const std::vector<uint32_t>& tracks, LogBy by);
    bool area() const;
    bool internal(const std::vector<uint32_t>& tracks) const;
    int create(const PlaylistSet* shown, const std::vector<uint32_t>& tracks, std::string& name, LogBy by);
    long remove_row(const std::string& source, size_t row, uint32_t track, LogBy by);
    long move_row(const std::string& source, size_t row, uint32_t track, int d, LogBy by);
    long move_to(const std::string& source, size_t row, uint32_t track, size_t to, LogBy by);
    bool drop(const std::string& source, LogBy by, bool unlink_file = true);
    bool saving(const std::string& source) const;
    bool there(const std::string& source) const;
    ListTook take_rows(const std::shared_ptr<ListIn>& in, std::string& why);
    int shift(const PlaylistSet& shown, const std::string& source, int d);
    void set_card(const std::string& id, uint32_t gen) { waits_.set_card(id, gen); }
    void poll(const std::string& card_id, uint32_t card_gen, bool holding, bool at_rest, bool card_ok);
    ListLoss take_lost() { return waits_.take_lost(); }
    bool lost_area() const { return waits_.lost_area(); }
    bool pending() const { return waits_.pending(); }
    bool wake(bool drain) const { return waits_.wake(drain); }
    ListWaits& waits() { return waits_; }
    std::string rename_refusal(const PlaylistSet* shown, const std::string& source, const std::string& name) const;
    int rename(const PlaylistSet* shown, const std::string& source, const std::string& name,
               std::function<bool()> card, std::string& to, LogBy by);
    bool renaming() const { return !moves_.empty(); }
    bool renaming(const std::string& source) const;
    std::vector<std::string> moving() const;
    std::vector<PlRenamed> take_renamed();

private:
    struct Edit {
        ListDoc d;
        bool adopted = false, gone = false, dirty = false;
        uint64_t moving = 0;
        uint32_t crc = 0;
        LogBy by = LogBy::Unknown;
        uint8_t taken = 0;
        std::shared_ptr<ListLog> logged = std::make_shared<ListLog>();
    };
    struct Move {
        uint64_t seq = 0;
        uint32_t card = 0;
        std::string from, to, name;
        bool adopted = false;
        LogBy by = LogBy::Unknown;
    };
    std::string root_of(const std::string& source) const;
    std::string file_of(const std::string& source) const;
    std::string order_root() const;
    std::string order_key() const;
    bool here(const Move& m) const;
    void init(Edit& e, const std::string& source) const;
    Edit* load(const std::string& source);
    bool fill(Edit& e);
    uint64_t save(Edit& e, LogBy by, const std::shared_ptr<ListIn>& in = nullptr, bool same = false);
    void unlink(const Edit& e);
    void settle(Edit& e);
    void leave_taken(const PlaylistSet* scanned);
    bool find_order();
    void drop_order();
    void own_order(const PlaylistSet& shown);
    void order_name(const std::string& from, const std::string& to);
    void save_order();

    Persist* persist_ = nullptr;
    ChgLog* log_ = nullptr;
    const M3uMoves* gap_ = nullptr;
    std::string root_, data_;
    std::shared_ptr<const Snapshot> snap_;
    std::shared_ptr<const KeyTable> keys_;
    std::vector<std::string> not_read_;
    std::map<std::string, Edit> edits_;
    ListWaits waits_;
    std::vector<Move> moves_;
    std::vector<std::string> order_;
    uint32_t rev_ = 1, card_ = 0;
    bool reread_owed_ = false, ordered_ = false, area_in_ = false;
};

}
