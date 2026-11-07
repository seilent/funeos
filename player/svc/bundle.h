#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "../sig/sig.h"
#include "manifest.h"

namespace fd {

constexpr size_t kSvcHeaderMax = 16384;
constexpr uint32_t kSvcBinaryMax = 8u << 20;
constexpr uint32_t kSvcIconsMax = 256u << 10;
constexpr uint32_t kSvcArchiveMax = 1u << 20;
constexpr size_t kSvcArchiveEntries = 256;
constexpr size_t kSvcArchiveNameMax = 64;
constexpr char kSvcArchiveMagic[] = "FNLUAAR1";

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
    Room,
    Icons,
    Archive,
    Fit,
};

const char* svc_sig_name(SvcSig s);

struct SvcHeader {
    sig::SvcStatement st;
    SvcManifest manifest;
    std::string bytes;
    size_t body = 0;
    bool test = false;
    uint64_t size() const { return bytes.size() + (uint64_t)st.icons_len + st.payload_len; }
};

std::string svc_statement_write(const sig::SvcStatement& s);
SvcSig svc_header_check(const uint8_t* p, size_t n, SvcHeader& out);
SvcSig svc_bundle_check(const uint8_t* p, size_t n, SvcHeader& out);
SvcSig svc_bundle_check(int fd, SvcHeader& out);
bool svc_archive_ok(const uint8_t* p, size_t n);
bool svc_icons_ok(const SvcManifest& m, const uint8_t* p, size_t n);
SvcSig svc_fits(const SvcHeader& h, uint8_t board, uint32_t image_seq, bool dev_image,
                SvcManifestError* why = nullptr);
std::string svc_pair_name(const SvcHeader& h);
std::string svc_pair_ext(const SvcHeader& h);

}
