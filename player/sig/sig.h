#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace fd::sig {

enum class Purpose { Firmware, Svc, Player = 3, Feed };
enum class Verdict { Ok, UnknownKey, Bad };

constexpr size_t kIdLen = 8;
constexpr size_t kPointLen = 65;
constexpr size_t kSigLen = 64;
constexpr size_t kShaLen = 32;
constexpr size_t kVersionMax = 64;
constexpr size_t kFwStatementMax = 512;
constexpr size_t kFwTrailerTail = 12;
constexpr size_t kSvcIdMax = 12;
constexpr size_t kSvcBoardsMax = 3;
constexpr size_t kPlStatementMax = 512;
constexpr size_t kPlBoardMax = 16;
constexpr size_t kPinLen = 16;
constexpr size_t kPlNotesMax = 8192;
constexpr uint64_t kPlHelperMax = 4194304;
constexpr size_t kChangeVersions = 16;
constexpr size_t kChangeLines = 3;
constexpr size_t kChangeText = 40;
constexpr size_t kFloorLines = 16;
constexpr size_t kFloorMax = 1u << 16;

struct Key {
    uint8_t id[kIdLen];
    uint8_t point[kPointLen];
};

const char* tag(Purpose p);
bool known(Purpose p, const uint8_t* id);
bool test_key(Purpose p, const uint8_t* id);
Verdict verify(Purpose p, const uint8_t* id, const uint8_t* body, size_t n, const uint8_t* sig);
Verdict verify_point(Purpose p, const uint8_t* point, const uint8_t* body, size_t n, const uint8_t* sig);
void key_id(const uint8_t* point, uint8_t* id);
uint32_t running_seq();
bool test_image();
std::string trust_mark();

class Sha256 {
public:
    Sha256();
    ~Sha256();
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;
    void add(const void* data, size_t n);
    void end(uint8_t* out);
    void peek(uint8_t* out) const;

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
enum class FwForm { None, Trailer, Damaged, Sidecar };

constexpr bool fw_board(std::string_view signed_for, std::string_view board)
{
    return signed_for == board || (signed_for == "a345" && (board == "a30" || board == "a40" || board == "a50"));
}

bool parse_fw(const uint8_t* p, size_t n, FwStatement& st);
bool fw_marked(const uint8_t* p, size_t n, std::string& statement);
size_t fw_tail(const uint8_t* end, size_t n, std::string& inside);
FwCheck check_fw(const FwStatement& st, const char* board, uint64_t size);
FwCheck verify_fw(const FwStatement& st);
FwCheck check_seq(const FwStatement& st, uint32_t floor);
const char* fw_reason(FwCheck c);
std::string fw_problem(const uint8_t* p, size_t n, const char* board, uint64_t size, const uint8_t* sha,
                       FwStatement& st);
FwCheck fw_read(int fd, uint64_t size, const char* sidecar, const char* board, FwStatement& st, uint64_t& image_size,
                FwForm& form, bool trailer = true);
uint64_t fw_body(int fd, uint64_t size, std::string& inside);
bool fw_statement(const std::string& image, FwStatement& st);

struct SvcStatement {
    uint8_t id[kIdLen] = {};
    std::string app;
    std::vector<uint8_t> boards;
    uint32_t version = 0;
    uint8_t major = 0;
    uint8_t kind = 0;
    uint32_t manifest_len = 0;
    uint8_t manifest_sha[kShaLen] = {};
    uint32_t icons_len = 0;
    uint8_t icons_sha[kShaLen] = {};
    uint32_t payload_len = 0;
    uint8_t payload_sha[kShaLen] = {};
    uint8_t sig[kSigLen] = {};
    std::string body;
};

enum class SvcCheck { Ok, Layout, Key, Signature };

bool parse_svc(const uint8_t* p, size_t n, SvcStatement& st, size_t& used);
SvcCheck verify_svc(const SvcStatement& st);

struct PlStatement {
    uint8_t id[kIdLen] = {};
    std::string board;
    std::string version;
    uint32_t seq = 0;
    uint8_t pin[kPinLen] = {};
    std::string pin_version;
    uint64_t size = 0;
    uint8_t sha[kShaLen] = {};
    uint16_t notes_size = 0;
    uint8_t notes_sha[kShaLen] = {};
    uint64_t helper_size = 0;
    uint8_t helper_sha[kShaLen] = {};
    uint8_t sig[kSigLen] = {};
    std::string body;
};

struct FloorLine {
    std::string build;
    uint32_t seq = 0;
};

struct LeftLine {
    std::string build, version;
    uint32_t seq = 0;
};

struct WentLine {
    std::string build, version, word;
    uint32_t seq = 0;
};

struct PrevLine {
    std::string build, version, sha;
    uint32_t seq = 0;
};

enum class PlCheck { Ok, Unsigned, File, Layout, Firmware, Key, Board, Size, Signature };

bool parse_pl(const uint8_t* p, size_t n, PlStatement& st);
PlCheck check_pl(const PlStatement& st, const char* board, bool gl, uint64_t size);
PlCheck verify_pl(const PlStatement& st);
const char* pl_reason(PlCheck c);
PlCheck pl_read(int fd, uint64_t size, const char* board, bool gl, PlStatement& st, uint64_t& elf_size);
bool pl_tail(int fd, uint64_t size);
bool version_ok(std::string_view v);
uint32_t fwseq(const std::string& v);
std::string fwver(uint32_t seq);
std::string changes_problem(const char* p, size_t n, std::string_view own);
std::vector<FloorLine> floor_parse(const std::string& text, std::vector<int>* skipped);
int floor_load(const std::string& path, std::vector<FloorLine>& out, std::vector<int>* skipped);
std::string floor_text(const std::vector<FloorLine>& lines);
uint32_t floor_seq(const std::vector<FloorLine>& lines, const std::string& build);
void floor_put(std::vector<FloorLine>& lines, const std::string& build, uint32_t seq);
std::vector<LeftLine> left_parse(const std::string& text, std::vector<int>* skipped);
std::string left_text(const std::vector<LeftLine>& lines);
void left_put(std::vector<LeftLine>& lines, const LeftLine& l);
void left_drop(std::vector<LeftLine>& lines, const std::string& build);
bool went_parse(const std::string& line, WentLine& w);
std::string went_text(const WentLine& w);
bool prev_parse(const std::string& line, PrevLine& p);
std::string prev_text(const PrevLine& p);
bool allow_parse(const std::string& line, PrevLine& p);
std::string allow_text(const PrevLine& p);
std::string pl_store_version(const std::string& name, const char* board);
std::string pl_back_name(const char* board, int n);
std::string pl_trailer(const std::string& statement);

}
