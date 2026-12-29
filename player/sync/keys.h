#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "noise.h"

namespace fd {

constexpr int64_t kSyncPendingMs = 600000;
constexpr int64_t kSyncClockStepMs = 300000;
constexpr uint64_t kSyncCtrBlock = 64;
constexpr size_t kSyncNameMax = 32;
constexpr size_t kSyncBoardMax = 16;
constexpr size_t kSyncAddrMax = 64;
constexpr const char* kSyncNewer = "sync data from a newer build";

struct SyncPeer {
    WebKey key{};
    uint64_t unit = 0;
    std::string name, board, addr, box;
    int64_t paired = 0, seen = 0;
};

struct SyncPending {
    SyncPairKeys keys;
    WebKey transcript{};
    SyncGroupId group{};
    bool from_a = false;
    std::string name, board, addr;
    int64_t until = 0;
};

enum class SyncAdmit { member, paired, refused };

class SyncKeys {
public:
    explicit SyncKeys(std::string dir);
    ~SyncKeys();
    SyncKeys(const SyncKeys&) = delete;
    SyncKeys& operator=(const SyncKeys&) = delete;

    bool load();
    bool remake();
    bool ready() const { return ready_; }
    const std::string& why() const { return why_; }
    const WebKey& key() const { return pub_; }
    std::unique_ptr<SyncHandshake> handshake(bool initiator, const SyncGroupId& group) const;
    [[nodiscard]] bool dh(const WebKey& peer, WebKey& out) const;
    [[nodiscard]] bool random(void* out, size_t n);
    [[nodiscard]] bool reply_group(const SyncGroupId* own, SyncGroupId& out);
    const std::vector<SyncPeer>& peers() const { return peers_; }
    const SyncPeer* peer(const WebKey& key) const;
    [[nodiscard]] bool put(const SyncPeer& p);
    [[nodiscard]] bool drop(const WebKey& key);
    [[nodiscard]] bool keep(const SyncPending& p, int64_t now);
    [[nodiscard]] bool unkeep();
    void expire(int64_t now);
    const SyncPending* pending(int64_t now) const;
    [[nodiscard]] bool next(const WebKey& key, uint64_t& out);
    void skip(const WebKey& key);
    [[nodiscard]] bool take(const WebKey& key, uint64_t v);
    [[nodiscard]] bool payload(const WebKey& key, int64_t now, std::string& out);
    [[nodiscard]] SyncAdmit admit(const WebKey& rs, const std::string& payload, int64_t now,
                                  const std::function<bool(const SyncBox&)>& good);
    static std::string ctr_name(const WebKey& key);

private:
    struct Ctr {
        uint64_t out = 0, sent = 0, in = 0, last = 0;
    };

    bool fail(const std::string& file, const std::string& what);
    void unkept();
    Ctr* ctr(const WebKey& key);
    bool save_ctr(const WebKey& key, const Ctr& c);
    bool save_peers(const std::vector<SyncPeer>& v);

    std::string dir_, why_;
    std::unique_ptr<WebRandom> rng_;
    WebKey priv_{}, pub_{};
    std::vector<SyncPeer> peers_;
    std::map<std::string, Ctr> ctrs_;
    SyncPending pending_;
    bool has_pending_ = false, ready_ = false;
};

}
