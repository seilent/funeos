#include "record.h"

#include <algorithm>
#include <cstring>

#include "gpt.h"

namespace fd::inst {

namespace {

constexpr size_t kRecEntries = kA105RecNames.size();
static_assert(kRecVersion == 1, "the installer reads records by kRecordV1");

void put64(uint8_t* p, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

void put_text(uint8_t* p, size_t n, const std::string& s) { memcpy(p, s.data(), std::min(s.size(), n - 1)); }

}

std::string install_sector(const A105Release& r, const std::string& model, int target, uint64_t floor)
{
    const UptEntry* e[kRecEntries] = {};
    for (size_t i = 0; i < kRecEntries; i++) {
        const std::string name = kA105RecNames[i];
        e[i] = name == "dtbo" ? r.dtbo_for(model) : r.entry(name);
        if (!e[i])
            return "";
    }
    if (target != 0 && target != 1)
        return "";
    uint8_t s[kMiscSector] = {};
    put_text(s, kBcbCommandSize, kBcbRecovery);
    uint8_t* p = s + kRecordAt;
    memcpy(p, kRecMagic, sizeof kRecMagic);
    p[recat::kVersion] = kRecVersion;
    p[recat::kKind] = (uint8_t)RecKind::Install;
    p[recat::kState] = (uint8_t)RecState::Armed;
    p[recat::kTarget] = (uint8_t)target;
    p[recat::kSource] = kRecCard;
    p[recat::kEntries] = (uint8_t)kRecEntries;
    put64(p + recat::kFileSize, r.size);
    memcpy(p + recat::kFileSha, r.sha, 32);
    put64(p + recat::kSeq, r.seq);
    put64(p + recat::kFloor, floor);
    memcpy(p + recat::kBootBefore, e[kRecEntries - 1]->sha, 32);
    for (size_t i = 0; i < kRecEntries; i++) {
        uint8_t* q = p + recat::kEntry + recat::kEntrySize * i;
        put_text(q, kRecName, kA105RecNames[i]);
        put64(q + recat::kEntryBytes, e[i]->size);
        memcpy(q + recat::kEntrySha, e[i]->sha, 32);
    }
    put_text(p + recat::kFile, kRecFile, kA105Board.file);
    uint32_t c = crc32(p, recat::kCrc);
    for (int i = 0; i < 4; i++)
        p[recat::kCrc + i] = (uint8_t)(c >> (8 * i));
    return std::string((const char*)s, sizeof s);
}

}
