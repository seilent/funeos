#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace fd::inst {

constexpr size_t kAdbTokenLen = 20, kAdbKeyBits = 2048, kAdbKeyWords = kAdbKeyBits / 32;
constexpr size_t kAdbBlobLen = 4 + 4 + kAdbKeyWords * 4 * 2 + 4, kAdbSigLen = kAdbKeyBits / 8;

int adb_rng(void* ctx, unsigned char* out, size_t n);

class AdbKey {
public:
    AdbKey();
    ~AdbKey();
    AdbKey(const AdbKey&) = delete;
    AdbKey& operator=(const AdbKey&) = delete;
    bool load(const std::string& pem);
    bool generate();
    bool ready() const { return ready_; }
    std::string pem() const;
    bool load_or_make(const std::string& path, std::string& why);
    std::string sign(const uint8_t* token, size_t n) const;
    std::string blob() const;
    std::string public_text(const std::string& name) const;
    std::string fingerprint() const;

private:
    void* pk_;
    bool ready_ = false;
};

std::string base64(const std::string& data);
std::string adb_key_name();

}
