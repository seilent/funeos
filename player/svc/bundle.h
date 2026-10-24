#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "../sig/sig.h"
#include "manifest.h"

namespace fd {

constexpr char kSvcStatementMagic[] = "FNSVCST1";
constexpr size_t kSvcMagicLen = 8;
constexpr size_t kSvcIdMax = 12;
constexpr size_t kSvcBoardsMax = 3;
constexpr size_t kSvcHeaderMax = 16384;
constexpr uint32_t kSvcBinaryMax = 8u << 20;

enum class SvcSig : uint8_t {
    Ok,
    Layout,
    Key,
    Signature,
    Statement,
    Manifest,
    Binary,
    Board,
    Band,
    Proto,
    Floor,
    Minimum,
    Transport,
    Missing,
    File,
    Elf,
    Io,
};

const char* svc_sig_name(SvcSig s);

struct SvcStatement {
    uint8_t key[sig::kIdLen] = {};
    std::string id;
    std::vector<uint8_t> boards;
    uint32_t version = 0;
    uint8_t major = 0;
    uint32_t manifest_len = 0;
    uint8_t manifest_sha[sig::kShaLen] = {};
    uint32_t binary_len = 0;
    uint8_t binary_sha[sig::kShaLen] = {};
};

struct SvcHeader {
    SvcStatement st;
    SvcManifest manifest;
    std::string bytes;
    size_t body = 0;
    bool test = false;
};

std::string svc_statement_write(const SvcStatement& s);
bool svc_statement_read(const uint8_t* p, size_t n, SvcStatement& s, size_t& used);
SvcSig svc_header_check(const uint8_t* p, size_t n, SvcHeader& out);
SvcSig svc_bundle_check(const uint8_t* p, size_t n, SvcHeader& out);
SvcSig svc_bundle_check(int fd, SvcHeader& out);
SvcSig svc_fits(const SvcHeader& h, uint8_t board, uint32_t image_seq, bool dev_image);
std::string svc_pair_name(const SvcHeader& h);

}
