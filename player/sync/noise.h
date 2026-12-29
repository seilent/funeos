#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "../link/proto.h"
#include "../link/webauth.h"

namespace fd {

using SyncNonce = std::array<uint8_t, 16>;
using SyncGroupId = std::array<uint8_t, 16>;

constexpr size_t kSyncMembers = 8;
constexpr size_t kSyncTags = 8;
constexpr size_t kSyncTagBytes = 8;
constexpr size_t kSyncGroupMax = 12288;
constexpr const char* kSyncNoiseName = "Noise_IK_25519_ChaChaPoly_SHA256";
constexpr const char* kSyncPrologue = "funeos-sync 1";
constexpr size_t kSyncMsg1Bytes = 32 + 48 + 8 + kWebAeadTag;
constexpr size_t kSyncMsg2Bytes = 32 + kWebAeadTag;
constexpr size_t kSyncBoxMax = kSyncGroupMax + 256;
constexpr size_t kSyncMsg1Max = kSyncMsg1Bytes + kSyncBoxMax;
constexpr size_t kSyncMsg2Max = kSyncMsg2Bytes + kSyncBoxMax;
constexpr size_t kSyncRecordMax = (size_t)proto::maxPayload + 256;
constexpr uint64_t kSyncNonceEnd = ~0ull;

struct SyncCipher {
    WebKey k{};
    uint64_t n = 0;
    bool on = false;

    SyncCipher() = default;
    ~SyncCipher() { clear(); }
    SyncCipher(const SyncCipher&) = delete;
    SyncCipher& operator=(const SyncCipher&) = delete;
    void clear();
    [[nodiscard]] bool seal(const std::string& ad, const std::string& in, std::string& out);
    [[nodiscard]] bool open(const std::string& ad, const std::string& in, std::string& out);
};

class SyncHandshake {
public:
    SyncHandshake(bool initiator, const WebKey& s, const WebKey& s_pub, std::string prologue);
    ~SyncHandshake();
    SyncHandshake(const SyncHandshake&) = delete;
    SyncHandshake& operator=(const SyncHandshake&) = delete;

    [[nodiscard]] bool write1(const WebKey& rs, const WebKey& e, const std::string& payload, std::string& out);
    [[nodiscard]] bool read1(const std::string& msg, WebKey& rs, std::string& payload);
    [[nodiscard]] bool write2(const WebKey& e, const std::string& payload, std::string& out);
    [[nodiscard]] bool read2(const std::string& msg, std::string& payload);
    [[nodiscard]] bool split(SyncCipher& tx, SyncCipher& rx);
    const WebKey& hash() const { return h_; }

private:
    bool start(const WebKey& rs);
    bool mix_key(const WebKey& ikm);
    bool mix_hash(const void* p, size_t n);
    bool dh(const WebKey& priv, const WebKey& pub);
    bool seal_hash(const std::string& in, std::string& out);
    bool open_hash(const std::string& in, std::string& out);

    bool initiator_;
    int step_ = 0;
    std::string prologue_;
    WebKey s_{}, s_pub_{}, e_{}, e_pub_{}, rs_{}, re_{}, h_{}, ck_{};
    SyncCipher c_;
};

class SyncReader {
public:
    explicit SyncReader(SyncCipher& rx) : rx_(rx) {}
    void feed(const void* p, size_t n);
    int next(std::string& plain);
    const std::string& why() const { return why_; }

private:
    SyncCipher& rx_;
    std::string buf_, why_;
};

[[nodiscard]] bool sync_public(const WebKey& priv, WebKey& pub);
std::string sync_prologue(const SyncGroupId& group);
[[nodiscard]] bool sync_record(SyncCipher& tx, const std::string& plain, std::string& out);

struct SyncPairKeys {
    WebKey box{}, confirm{};

    ~SyncPairKeys();
};

struct SyncPairSide {
    WebKey e{};
    SyncNonce n{};
    std::string name, board;
    bool grouped = false;
    SyncGroupId group{};
};

struct SyncBox {
    WebKey key{};
    uint64_t unit = 0, highest = 0;
    int64_t wall = -1;
    std::string record;
};

[[nodiscard]] bool sync_commit(const WebKey& e, const SyncNonce& n, WebKey& out);
[[nodiscard]] bool sync_sas(const WebKey& ea, const WebKey& eb, const SyncNonce& na, const SyncNonce& nb,
                            uint32_t& out);
[[nodiscard]] bool sync_pair_keys(const uint8_t* shared, const WebKey& ea, const WebKey& eb, const SyncNonce& na,
                                  const SyncNonce& nb, SyncPairKeys& out);
[[nodiscard]] bool sync_transcript(const WebKey& commit, const SyncPairSide& b, const SyncPairSide& a, WebKey& out);
[[nodiscard]] bool sync_pair_group(const SyncGroupId* own, const SyncPairSide& b, const SyncPairSide& a,
                                   SyncGroupId& out);
[[nodiscard]] bool sync_box_seal(const SyncPairKeys& k, bool from_a, const WebKey& transcript, const SyncBox& b,
                                 std::string& out);
[[nodiscard]] bool sync_box_open(const SyncPairKeys& k, bool from_a, const WebKey& transcript,
                                 const std::string& in, SyncBox& out);

}
