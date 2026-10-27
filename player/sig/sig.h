#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace fd::sig {

enum class Purpose { Firmware };
enum class Verdict { Ok, UnknownKey, Bad };

constexpr size_t kIdLen = 8;
constexpr size_t kPointLen = 65;
constexpr size_t kSigLen = 64;
constexpr size_t kShaLen = 32;
constexpr size_t kVersionMax = 64;
constexpr size_t kFwStatementMax = 512;

struct Key {
    uint8_t id[kIdLen];
    uint8_t point[kPointLen];
};

const char* tag(Purpose p);
bool known(Purpose p, const uint8_t* id);
bool test_key(Purpose p, const uint8_t* id);
Verdict verify(Purpose p, const uint8_t* id, const uint8_t* body, size_t n, const uint8_t* sig);
void key_id(const uint8_t* point, uint8_t* id);
uint32_t running_seq();
bool test_image();

class Sha256 {
public:
    Sha256();
    ~Sha256();
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;
    void add(const void* data, size_t n);
    void end(uint8_t* out);

private:
    void* ctx_;
};

void sha256(const void* data, size_t n, uint8_t* out);

struct FwStatement {
    uint8_t id[kIdLen] = {};
    std::string board;
    std::string version;
    uint32_t seq = 0;
    uint64_t size = 0;
    uint8_t sha[kShaLen] = {};
    uint8_t sig[kSigLen] = {};
    std::string body;
};

enum class FwCheck { Ok, Layout, Key, Board, Size, Older, Signature };

bool parse_fw(const uint8_t* p, size_t n, FwStatement& st);
FwCheck check_fw(const FwStatement& st, const char* board, uint64_t size);
FwCheck verify_fw(const FwStatement& st);
FwCheck check_seq(const FwStatement& st, uint32_t floor);
const char* fw_reason(FwCheck c);
std::string fw_problem(const uint8_t* p, size_t n, const char* board, uint64_t size, const uint8_t* sha,
                       FwStatement& st);

}
