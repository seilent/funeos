#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "noise.h"

namespace fd {

class SyncKeys;

constexpr const char* kSyncBeaconMagic = "FSB1";
constexpr size_t kSyncBeaconHead = 24;
constexpr size_t kSyncBeaconBytes = kSyncBeaconHead + kSyncTags * kSyncTagBytes;
constexpr size_t kSyncBeaconName = 32;
constexpr size_t kSyncBeaconVisibleBytes = kSyncBeaconBytes + kSyncBeaconName + 1;
constexpr uint8_t kSyncBeaconVersion = 1;
constexpr uint8_t kSyncBeaconVisible = 1;
constexpr size_t kSyncSentNonces = 16;
constexpr size_t kSyncTryIps = 16;
constexpr int64_t kSyncTryIpMs = 30000;
constexpr size_t kSyncTryBudget = 10;
constexpr int64_t kSyncTryRefillMs = 30000;

using SyncTag = std::array<uint8_t, kSyncTagBytes>;

struct SyncBeacon {
    uint16_t port = 0;
    SyncNonce nonce{};
    std::array<SyncTag, kSyncTags> tags{};
    bool visible = false;
    std::string name, board, sealed;
};

[[nodiscard]] bool sync_beacon_key(const uint8_t* shared, WebKey& out);
[[nodiscard]] bool sync_beacon_tag(const WebKey& kb, const WebKey& sender, const std::string& addr,
                                   const std::string& sealed, SyncTag& out);
uint8_t sync_board_code(const std::string& board);
std::string sync_board_name(uint8_t code);

class SyncBeacons {
public:
    explicit SyncBeacons(SyncKeys& keys) : keys_(keys) {}
    ~SyncBeacons() { forget(); }
    SyncBeacons(const SyncBeacons&) = delete;
    SyncBeacons& operator=(const SyncBeacons&) = delete;
    [[nodiscard]] bool members(const std::vector<WebKey>& peers);
    [[nodiscard]] bool build(const std::string& own, uint16_t port, bool visible, const std::string& name,
                             const std::string& board, std::string& out);
    bool parse(const std::string& from, const std::string& own, const std::string& d, SyncBeacon& out) const;
    [[nodiscard]] bool match(const std::string& from, const SyncBeacon& b, WebKey& out) const;

private:
    struct Member {
        WebKey key{}, kb{};
    };

    void forget();

    SyncKeys& keys_;
    std::vector<Member> members_;
    std::deque<SyncNonce> sent_;
};

class SyncTries {
public:
    bool take(const std::string& ip, bool member, int64_t t, bool pairs = false);

private:
    struct Ip {
        std::string ip;
        int64_t at = 0;
        bool twice = false;
    };

    std::vector<Ip> ips_;
    WebCap cap_{kSyncTryBudget, kSyncTryRefillMs, kSyncTryRefillMs * (int64_t)kSyncTryBudget};
};

}
