#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <sys/types.h>
#include <vector>

#include "../sig/sig.h"
#include "bundle.h"

namespace fd {

struct SvcMinimum {
    std::string id;
    uint32_t version = 0;
};

std::vector<SvcMinimum> svc_compiled_minimum();

struct SvcFloorEntry {
    std::string id;
    uint8_t major = 0;
    uint32_t version = 0;
    uint8_t key[sig::kIdLen] = {};
};

constexpr size_t kSvcFloorMax = 256;

int svc_read_owned(const std::string& path, uid_t owner, size_t cap, std::vector<uint8_t>& out);

class SvcFloor {
public:
    bool load(const std::string& path, uid_t owner = 0);
    bool parse(const uint8_t* p, size_t n);
    std::string bytes() const;
    SvcSig check(const std::string& id, uint8_t major, uint32_t version) const;
    bool raise(const sig::SvcStatement& st);
    const SvcFloorEntry* find(const std::string& id, uint8_t major) const;
    const std::vector<SvcFloorEntry>& all() const { return entries_; }
    bool ok() const { return ok_; }
    bool missing() const { return missing_; }

private:
    friend class SvcInstalls;
    friend struct SvcSigTest;

    std::vector<SvcMinimum> minimum_ = svc_compiled_minimum();
    std::string path_;
    uid_t owner_ = 0;
    std::vector<SvcFloorEntry> entries_;
    bool ok_ = false, missing_ = false;
};

}
