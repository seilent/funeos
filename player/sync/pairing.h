#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

#include "keys.h"
#include "noise.h"
#include "view.h"

namespace fd {

constexpr size_t kSyncSideBytes = 32 + 16 + 1 + 16 + 1 + kSyncNameMax;

struct SyncPairMe {
    std::string name, board;
    bool grouped = false;
    SyncGroupId group{};
};

enum class SyncPairStep : uint8_t { Idle, Called, Answered, Digits, Done, Ended };

class SyncPairing {
public:
    explicit SyncPairing(SyncKeys& keys) : keys_(keys) {}
    ~SyncPairing() { clear(); }
    SyncPairing(const SyncPairing&) = delete;
    SyncPairing& operator=(const SyncPairing&) = delete;

    [[nodiscard]] bool call(const SyncPairMe& me, std::string& out);
    [[nodiscard]] bool called(const SyncPairMe& me, const std::string& in, std::string& out);
    [[nodiscard]] bool answered(const std::string& in, std::string& out);
    [[nodiscard]] bool shown(const std::string& in);
    [[nodiscard]] bool ok(const SyncBox& mine, const std::string& addr, int64_t wall, std::string& out);
    [[nodiscard]] bool box(const std::string& in, const std::function<SyncPairEnd(const SyncBox&)>& good);
    [[nodiscard]] bool settle(int64_t wall);
    void end(SyncPairEnd why);

    SyncPairStep step() const { return step_; }
    SyncPairEnd why() const { return why_; }
    uint32_t digits() const { return digits_; }
    const SyncPairSide& them() const { return a_side_ ? b_ : a_; }
    const SyncBox& theirs() const { return theirs_; }
    const SyncGroupId& group() const { return group_; }
    bool pressed() const { return pressed_; }
    bool has_box() const { return has_box_; }
    bool owed() const { return owed_; }

private:
    bool make(const SyncPairMe& me, SyncPairSide& side);
    bool agree();
    bool fail(SyncPairEnd why);
    void clear();

    SyncKeys& keys_;
    SyncPairStep step_ = SyncPairStep::Idle;
    SyncPairEnd why_ = SyncPairEnd::None;
    bool a_side_ = false, pressed_ = false, has_box_ = false, owed_ = false;
    WebKey priv_{}, commit_{}, transcript_{};
    SyncPairSide a_, b_;
    SyncPairKeys pair_;
    SyncGroupId group_{};
    SyncBox theirs_;
    std::string sealed_, addr_;
    uint32_t digits_ = 0;
};

std::string sync_side_bytes(const SyncPairSide& s);
[[nodiscard]] bool sync_side_parse(const std::string& in, SyncPairSide& out);

}
