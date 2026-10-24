#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <sys/types.h>
#include <vector>

#include "../sig/sig.h"
#include "floor.h"

namespace fd {

constexpr char kSvcIndexMagic[] = "FSVCIX01";
constexpr size_t kSvcIndexSigLen = 8 + sig::kIdLen + 4 + sig::kShaLen + sig::kSigLen;
constexpr size_t kSvcIndexMax = 65536;
constexpr size_t kSvcIndexEntries = 64;
constexpr size_t kSvcUrlMax = 512;
constexpr int64_t kSvcIndexDays = 90;
constexpr int64_t kSvcIssueAhead = 86400;
constexpr size_t kSvcSeqMax = 64;

enum class SvcIndexError : uint8_t { None, Layout, Key, Signature, Json, Field, Url, Host, Expiry, Replay, Store };

const char* svc_index_error_name(SvcIndexError e);

struct SvcIndexEntry {
    std::string id, url;
    uint32_t version = 0, min_image = 0, max_image = 0;
    uint8_t major = 0;
    std::vector<uint8_t> boards;
    uint64_t size = 0;
    uint8_t sha[sig::kShaLen] = {};
};

struct SvcIndex {
    uint8_t key[sig::kIdLen] = {};
    uint8_t json_sha[sig::kShaLen] = {};
    uint32_t seq = 0;
    int64_t issued = 0, expires = 0;
    bool stale = false, test = false;
    std::vector<SvcIndexEntry> entries;
};

std::string svc_index_body(const uint8_t* key, const uint8_t* json, size_t n);
SvcIndexError svc_index_parse(const uint8_t* json, size_t n, const std::string& url, SvcIndex& out);
SvcIndexError svc_index_check(const uint8_t* sigp, size_t sn, const uint8_t* json, size_t jn, const std::string& url,
                              int64_t now_s, SvcIndex& out);
const SvcIndexEntry* svc_index_pick(const SvcIndex& idx, const std::string& id, uint8_t board, uint32_t image_seq,
                                    bool dev_image, const SvcFloor& floor);

struct SvcSeqEntry {
    uint8_t key[sig::kIdLen] = {};
    std::string url;
    uint32_t seq = 0;
    uint8_t json_sha[sig::kShaLen] = {};
};

class SvcIndexSeq {
public:
    bool load(const std::string& path, uid_t owner = 0);
    bool parse(const uint8_t* p, size_t n);
    std::string bytes() const;
    SvcIndexError check(const SvcIndex& idx, const std::string& url) const;
    SvcIndexError accept(const SvcIndex& idx, const std::string& url);
    const std::vector<SvcSeqEntry>& all() const { return entries_; }
    bool ok() const { return ok_; }

private:
    std::string path_;
    std::vector<SvcSeqEntry> entries_;
    bool ok_ = false;
};

}
