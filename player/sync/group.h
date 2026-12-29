#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "bytes.h"
#include "keys.h"
#include "noise.h"

namespace fd {

constexpr size_t kSyncCards = 8, kSyncSinceMax = kSyncCards + 2, kSyncModeLines = 16, kSyncOuts = 32, kSyncLeft = 32;
constexpr size_t kSyncOutMax = 255, kSyncSetMax = 1200;
constexpr size_t kSyncSetFixed = 36 + 16 * kSyncSinceMax + 9 * kSyncModeLines;
constexpr size_t kSyncSetOuts = kSyncSetMax - kSyncSetFixed;
constexpr size_t kSyncMemberHead = 32 + 16 + 2 + kSyncNameMax + 2 + kSyncBoardMax + 1;
static_assert(59 + kSyncMembers * (kSyncMemberHead + kSyncSetMax) + kSyncLeft * 40 <= kSyncGroupMax);

enum class SyncMode : uint8_t { Fill, Sync, Primary };
enum class SyncKnew : uint8_t { Fill, Sync, Me, Other, None };

struct SyncSince {
    uint64_t storage = 0, stamp = 0;
};

struct SyncLine {
    uint64_t from = 0;
    SyncKnew knew = SyncKnew::Fill;
};

struct SyncOut {
    std::string what;
    uint64_t lifted = 0;
};

struct SyncSet {
    uint64_t stamp = 0, unit = 0, card = 0, area = 0;
    bool removes = true;
    std::vector<SyncSince> since;
    std::vector<SyncLine> lines;
    std::vector<SyncOut> outs;

    uint64_t since_of(uint64_t storage) const;
    uint64_t newest_since() const;
    SyncKnew knew(uint64_t at) const;
    bool holds(uint64_t storage) const { return storage && (storage == card || storage == area); }
    [[nodiscard]] bool join(uint64_t storage, uint64_t at);
    void leave(uint64_t storage);
    void note(SyncKnew k, uint64_t at);
    [[nodiscard]] bool exclude(const std::string& what);
    [[nodiscard]] bool lift(const std::string& what, uint64_t at);
    void clear_lifted(uint64_t at);
};

struct SyncMember {
    WebKey key{};
    uint64_t admitted = 0, named = 0;
    std::string name, board;
    SyncSet set;
};

struct SyncGone {
    WebKey key{};
    uint64_t removed = 0;
};

struct SyncGroup {
    SyncGroupId id{};
    SyncMode mode = SyncMode::Fill;
    WebKey primary{};
    uint64_t stamp = 0;
    std::vector<SyncMember> members;
    std::vector<SyncGone> left;

    const SyncMember* live(const WebKey& key) const;
    const SyncMember* maker(uint64_t unit) const;
    SyncKnew knows(const WebKey& me) const;
    uint64_t highest() const;
};

std::string sync_set_bytes(const SyncSet& s);
[[nodiscard]] bool sync_group_bytes(const SyncGroup& g, std::string& out);
[[nodiscard]] bool sync_group_parse(const std::string& b, SyncGroup& out);

class SyncRecord {
public:
    explicit SyncRecord(const WebKey& me) : me_(me) {}
    const SyncGroup& group() const { return g_; }
    const WebKey& me() const { return me_; }
    const SyncSet& own() const { return own_; }
    const SyncMember* self() const { return g_.live(me_); }
    void start(const SyncGroupId& id);
    void set_own(const SyncSet& s);
    void set_mode(SyncMode m, const WebKey& primary, uint64_t at);
    [[nodiscard]] bool admit(WebKey key, const std::string& name, const std::string& board, uint64_t at);
    [[nodiscard]] bool remove(WebKey key, uint64_t at);
    [[nodiscard]] bool merge(const SyncGroup& theirs, uint64_t limit, size_t& refused);
    [[nodiscard]] bool start_over(uint64_t limit, const std::function<bool(uint64_t&)>& stamp);
    bool stale() const;
    SyncGot load(const std::string& path, std::string& why);
    [[nodiscard]] bool save(const std::string& path) const;

private:
    void settle(SyncGroup& g) const;

    WebKey me_{};
    SyncGroup g_;
    SyncSet own_;
    uint64_t own_seen_ = 0;
};

}
