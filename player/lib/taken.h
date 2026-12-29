#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "chglog.h"
#include "m3u.h"
#include "took.h"

namespace fd {

class Persist;

constexpr const char* kListBefore = ".before";

struct RowWon {
    uint64_t stamp = 0, origin = 0, by = 0;
    int64_t at = 0;
    uint8_t clock = 0;
    LogBy by_kind = LogBy::Unknown;
    bool own = false;
    uint64_t act = 0;
};

struct ListMoved {
    std::unordered_map<std::string, std::string> from;
};

struct TakeLook {
    std::atomic<bool> done{false}, stored{false};
    uint32_t rev = 0;
    std::unordered_set<uint64_t> later, even;
    std::unordered_map<uint64_t, uint64_t> acts;
    std::unordered_map<uint64_t, RowWon> lost;
    std::unordered_map<std::string, RowWon> beaten;
};

struct ListRowAt {
    uint64_t key = 0, before = 0, stamp = 0, origin = 0;
};

struct RowHad {
    uint64_t key = 0, stamp = 0, origin = 0;
};

struct ListRowIn {
    uint64_t key = 0, before = 0, stamp = 0, origin = 0, by = 0, act = 0;
    int64_t at = 0;
    uint32_t n = 0;
    uint8_t flags = 0, clock = 0;
    LogBy by_kind = LogBy::Unknown;
    bool own = false, area = false, lost = false, even = false;
    std::string row;

    bool gone() const { return flags & kLogGone; }
};

struct ListIn {
    std::string list, other;
    bool area = false, made = false, own = false, losses = false, primary = false;
    LogEntry entry;
    std::vector<ListRowIn> rows;
    std::vector<RowHad> had;
    std::unordered_map<uint64_t, uint64_t> through;
    uint64_t seen = 0;
    size_t refused = 0;
    std::shared_ptr<TakeLook> look;
    Took took;
};

struct MarkIn {
    LogEntry entry;
    bool own = false, area = false, here = true;
};

struct MarksIn {
    LogKind kind = LogKind::Pin;
    bool losses = false;
    std::vector<MarkIn> marks;
    std::vector<RowHad> had;
    uint64_t seen = 0;
    std::shared_ptr<TakeLook> look;
    Took took;
};

struct ListBuilt {
    M3u doc;
    size_t added = 0, removed = 0;
    bool same = false;
    const char* why = nullptr;
    std::vector<std::pair<std::string, std::string>> no;
    std::vector<uint64_t> unfit, lost;
    std::unordered_map<uint64_t, uint64_t> through;
};

bool row_split(const std::string& value, std::string& row, uint32_t& n, uint64_t& before);
std::vector<uint64_t> list_row_order(const std::vector<ListRowAt>& rows, const std::vector<uint64_t>& now);
ListBuilt list_take(M3u doc, const std::string& dir, const std::string& root, const std::string& source,
                    const std::vector<ListRowIn>& in, const std::vector<RowHad>& had);
std::vector<ListRowIn> list_missing(const std::string& source, const std::vector<std::string>& old,
                                    const std::vector<std::string>& now, const std::unordered_set<std::string>& skip);
bool take_looked(Persist& p, std::shared_ptr<TakeLook>& look, uint32_t rev,
                 std::function<void(TakeLook& look)> work);
bool mine_later(ChgLog& log, uint64_t scope, LogKind kind, uint64_t key, const RowHad& theirs, bool own, uint64_t seen);
void list_later(ChgLog& log, const ListIn& in, TakeLook& look);
LogRowsAs list_entries(const std::string& source, const std::vector<std::string>& now, const ListIn& in);
LogRowsAs list_beaten(std::shared_ptr<const TakeLook> look);
LogRowsAs list_moved(ChgLog& log, uint64_t card, const std::string& list, std::shared_ptr<const ListMoved> moved,
                     LogRowsAs as);
LogEntry row_gone(const std::string& list, const ListRowIn& r, const RowWon& by);

}
