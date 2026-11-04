#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace fd::con {

inline constexpr const char* kUuid = "0f5b37ce-0da9-4674-98a9-2d4173697379";
inline constexpr const char* kProfilePath = "/funeos/console";
inline constexpr int kChannel = 23;
inline constexpr uint8_t kMajor = 1, kMinor = 0;
inline constexpr size_t kHeader = 8, kTag = 16, kMac = 32, kNonce = 32, kKey = 32;
inline constexpr uint32_t kMaxPayload = 32768;
inline constexpr int kPreAuthFrames = 64;
inline constexpr int64_t kAuthMs = 60000, kIdleMs = 60000;
inline constexpr size_t kBatch = 4;
inline constexpr uint32_t kRunDefaultMs = 30000, kRunMaxMs = 3600000;
inline constexpr uint32_t kCapDefault = 1u << 20, kCapMax = 16u << 20;
inline constexpr int64_t kKillGraceMs = 2000, kDrainMs = 2000;
inline constexpr uint64_t kPutSpare = 8ull << 20;
inline constexpr int kLockoutTries = 3;
inline constexpr int64_t kLockoutMs = 600000;
inline constexpr size_t kLogCap = 256 * 1024, kLogLast = 64 * 1024;

enum Type : uint8_t {
    Hello = 1,
    Auth = 2,
    Proof = 3,
    Err = 4,
    Ping = 5,
    Pong = 6,
    Run = 7,
    Out = 8,
    Exit = 9,
    Kill = 10,
    Get = 11,
    Data = 12,
    End = 13,
    Put = 14,
    Ok = 15,
    Bg = 16
};

inline constexpr uint8_t kNoHold = 1, kStderr = 1;
inline constexpr char kCli = 'C', kDev = 'D';
inline constexpr char kStBusy = 'B', kStIdle = 'I', kStDone = 'D', kStMac = 'M';

struct Frame {
    uint8_t type = 0, flags = 0;
    uint16_t job = 0;
    std::string body;
};

void put_u16(std::string& s, uint16_t v);
void put_u32(std::string& s, uint32_t v);
void put_u64(std::string& s, uint64_t v);
uint16_t get_u16(const void* p);
uint32_t get_u32(const void* p);
uint64_t get_u64(const void* p);

void header(uint8_t* h, uint32_t len, uint8_t type, uint8_t flags, uint16_t job);
void parse_header(const uint8_t* h, uint32_t& len, Frame& f);
std::string encode(const Frame& f);

class Hmac {
public:
    Hmac(const uint8_t* key, size_t n);
    ~Hmac();
    Hmac(const Hmac&) = delete;
    Hmac& operator=(const Hmac&) = delete;
    void add(const void* data, size_t n);
    void end(uint8_t* out);

private:
    uint8_t pad_[64];
    void* ctx_;
};

void sha256(const void* data, size_t n, uint8_t* out);
void hmac(const uint8_t* key, size_t kn, const void* data, size_t n, uint8_t* out);
bool same(const uint8_t* a, const uint8_t* b, size_t n);
void wipe(void* p, size_t n);
void proof(const uint8_t* key, const char* label, const uint8_t* nd, const uint8_t* nc, uint8_t* out);
void tag(const uint8_t* ks, char dir, uint64_t ctr, const uint8_t* h, const void* body, size_t n, uint8_t* out);
std::string seal(const uint8_t* ks, char dir, uint64_t ctr, const Frame& f);
std::string hex(const void* p, size_t n);
bool unhex(const std::string& s, std::string& out);

}
