#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace fd {

constexpr size_t kSealKeyBytes = 32;
constexpr size_t kSealNonceBytes = 12;
constexpr size_t kSealTagBytes = 16;
constexpr size_t kSealHead = 4 + 1 + kSealNonceBytes;

struct SealKind {
    uint8_t id;
    const char* label;
};

bool seal_random(uint8_t* out, size_t n);
size_t seal_size(size_t plain);
bool seal_pbkdf2_sha1(std::string_view pass, std::string_view salt, unsigned rounds, uint8_t* out, size_t n);

class SealKey {
public:
    SealKey() = default;
    ~SealKey() { clear(); }
    SealKey(const SealKey&) = delete;
    SealKey& operator=(const SealKey&) = delete;

    bool set(const uint8_t* key, size_t n);
    void clear();
    bool ready() const { return ready_; }
    bool seal(const SealKind& kind, const std::string& context, const std::string& plain, std::string& out) const;
    bool open(const SealKind& kind, const std::string& context, const std::string& sealed, std::string& plain) const;
    bool hkdf(const char* info, const uint8_t* salt, size_t salt_n, uint8_t* out, size_t n) const;

private:
    bool derive(const SealKind& kind, uint8_t* out) const;

    uint8_t key_[kSealKeyBytes] = {};
    bool ready_ = false;
};

}
