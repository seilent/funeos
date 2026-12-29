#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../lib/chglog.h"
#include "judge.h"

namespace fd {

constexpr size_t kSyncGroups = 1024;
constexpr uint16_t sync_bit(LogKind k) { return (uint16_t)(1u << (uint8_t)k); }
constexpr uint16_t kSyncKindsAll = (1u << kLogKinds) - 1;
constexpr uint16_t kSyncKindsOwn = sync_bit(LogKind::Preset) | sync_bit(LogKind::EqFile) | sync_bit(LogKind::Setting) |
                                   sync_bit(LogKind::History);

using SyncSums = std::array<uint64_t, kSyncGroups>;
using SyncWalk = std::function<int(LogKind, uint64_t, bool, const std::function<bool(const LogRec&)>&)>;

struct SyncSource {
    SyncAt at = SyncAt::Own;
    SyncWalk walk;
};

struct SyncDir {
    std::string leaf;
    uint64_t fold = 0, exact = 0, gone = 0;
    uint32_t up = 0;
    uint8_t at = 0;
    bool live = false, shared = false;
};

struct SyncTwin {
    uint64_t fold = 0;
    uint32_t item = 0, dir = 0, stem = 0;
};

struct SyncEntry {
    LogEntry e;
    SyncState state = SyncState::None;
    SyncAt at = SyncAt::Own;
    bool whole = true, bare = false;
};

constexpr size_t kSyncItemsMax = 131072, kSyncDirsMax = 32768, kSyncDeep = 32, kSyncTextMax = 4194304;

std::string sync_twin(const std::string& path);
bool sync_name_ok(LogKind kind, const std::string& name);

class SyncOuts {
public:
    explicit SyncOuts(const SyncSet& s);
    bool out(LogKind kind, const std::string& name, std::string& fold, uint64_t& lifted) const;

private:
    struct Word {
        uint16_t kinds = 0;
        uint8_t form = 0;
        std::string text;
        uint64_t lifted = 0;
    };
    std::vector<Word> words_;
};
struct SyncLocal {
    struct Row {
        uint64_t key = 0, stamp = 0;
    };

    std::unordered_map<uint64_t, Row> rows[3];
    std::unordered_map<uint64_t, uint64_t> before;
};

using SyncBare = std::array<std::unordered_set<uint64_t>, 3>;

size_t sync_group_of(LogKind kind, uint64_t key);
int64_t sync_book_time(const LogItem& i);
bool sync_row_before(const std::string& value, uint64_t& before);

class SyncTable {
public:
    SyncTable(const SyncGroup& g, const SyncMember& holder, const SyncMember& other, uint16_t kinds,
              uint64_t limit = ~0ull)
        : group_(g), holder_(holder), other_(other), kinds_(kinds), limit_(limit), outs_{SyncOuts(holder.set),
                                                                                        SyncOuts(other.set)}
    {
    }
    const std::string& why() const { return why_; }
    size_t refused() const { return refused_; }
    int load(const std::vector<SyncSource>& from);
    bool entry(SyncAt at, LogKind kind, const LogRec& r, SyncEntry& x) const;
    bool sends(const SyncEntry& x) const;
    bool add(const SyncEntry& e);
    void seal();
    void sums(SyncSums& out) const;
    const SyncItem* find(LogKind kind, uint64_t key) const;
    const std::vector<SyncItem>& items() const { return items_; }
    uint64_t local(SyncAt at, LogKind kind, uint64_t key) const;
    const std::shared_ptr<SyncLocal>& locals() const { return local_; }
    void use_bare(std::shared_ptr<const SyncBare> b) { bare_ = std::move(b); }
    void use(std::shared_ptr<SyncLocal> l) { local_ = std::move(l); }
    uint64_t moved_from(uint64_t key) const;
    const std::vector<SyncTwin>& twins() const { return twins_; }
    const std::vector<SyncDir>& dirs() const { return dirs_; }
    const SyncDir* dir(uint64_t exact) const;
    const std::vector<SyncTwin>& lists() const { return lists_; }
    uint64_t list_of(uint64_t row) const;
    uint64_t song_of(LogKind kind, uint64_t key) const;
    uint64_t lift_of(LogKind kind, uint64_t key) const;
    const std::string* name_of(uint64_t key) const;
    std::string dir_path(uint32_t dir) const;
    void names_against(const SyncTable* other) { against_ = other; }
    void mark_shared(const std::vector<bool>& differ);
    bool has_twin(uint64_t fold, uint64_t key) const;
    bool shared(SyncAt at, LogEntry& e) const;
    void acts_against(const SyncTable& theirs);

private:
    using Pairs = std::unordered_map<uint64_t, uint64_t>;

    struct Lift {
        LogKind kind;
        uint64_t key, stamp;
    };

    int rows(const SyncSource& s);
    uint32_t dir_of_file(const std::string& name);

    const SyncGroup& group_;
    const SyncMember& holder_;
    const SyncMember& other_;
    uint16_t kinds_;
    uint64_t limit_;
    SyncOuts outs_[2];
    std::string why_;
    size_t refused_ = 0, text_ = 0;
    std::vector<SyncItem> items_;
    std::vector<Lift> lifts_;
    std::shared_ptr<SyncLocal> local_ = std::make_shared<SyncLocal>();
    std::shared_ptr<const SyncBare> bare_;
    Pairs moved_;
    std::vector<SyncTwin> twins_, lists_;
    std::vector<std::pair<uint64_t, uint64_t>> row_list_;
    std::vector<Lift> songs_;
    std::vector<SyncDir> dirs_ = std::vector<SyncDir>(1);
    std::unordered_map<uint64_t, uint32_t> dir_at_;
    std::unordered_map<uint64_t, std::string> names_;
    const SyncTable* against_ = nullptr;
    std::string last_dir_;
    uint32_t last_ = 0;
};

}
