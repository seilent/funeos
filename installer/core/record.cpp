#include "record.h"

#include <algorithm>
#include <cstring>

#include "gpt.h"
#include "slots.h"

namespace fd::inst {

namespace {

constexpr uint8_t kRecMagic[8] = {'F', 'N', 'U', 'P', 'D', '1', 0, 0};
constexpr uint8_t kRecVersion = 1, kKindInstall = 3, kStateArmed = 1, kSourceCard = 2;
constexpr size_t kRecEntries = 4, kRecName = 16, kRecFile = 64, kRecCrcAt = 444;
constexpr const char* kRecNames[kRecEntries] = {"system", "dtbo", "vbmeta", "boot"};

void put64(uint8_t* p, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

void put_text(uint8_t* p, size_t n, const std::string& s) { memcpy(p, s.data(), std::min(s.size(), n - 1)); }

}

std::string install_sector(const Release& r, const std::string& model, int target, uint64_t floor)
{
    const UptEntry* e[kRecEntries] = {r.entry("system"), r.dtbo_for(model), r.entry("vbmeta"), r.entry("boot")};
    for (const UptEntry* x : e)
        if (!x)
            return "";
    if (target != 0 && target != 1)
        return "";
    uint8_t s[kMiscSector] = {};
    put_text(s, kBcbCommand, kBcbRecovery);
    uint8_t* p = s + kRecordAt;
    memcpy(p, kRecMagic, sizeof kRecMagic);
    p[8] = kRecVersion;
    p[9] = kKindInstall;
    p[10] = kStateArmed;
    p[13] = (uint8_t)target;
    p[14] = kSourceCard;
    p[15] = (uint8_t)kRecEntries;
    put64(p + 16, r.size);
    memcpy(p + 24, r.sha, 32);
    put64(p + 56, r.seq);
    put64(p + 64, floor);
    memcpy(p + 72, e[kRecEntries - 1]->sha, 32);
    for (size_t i = 0; i < kRecEntries; i++) {
        uint8_t* q = p + 104 + 56 * i;
        put_text(q, kRecName, kRecNames[i]);
        put64(q + 16, e[i]->size);
        memcpy(q + 24, e[i]->sha, 32);
    }
    put_text(p + 328, kRecFile, kUptFile);
    uint32_t c = crc32(p, kRecCrcAt);
    for (int i = 0; i < 4; i++)
        p[kRecCrcAt + i] = (uint8_t)(c >> (8 * i));
    return std::string((const char*)s, sizeof s);
}

SectorView sector_view(const std::string& sector)
{
    SectorView v;
    if (sector.size() < kMiscSector)
        return v;
    const uint8_t* s = (const uint8_t*)sector.data();
    v.bcb.assign((const char*)s, strnlen((const char*)s, kBcbCommand));
    const uint8_t* p = s + kRecordAt;
    uint32_t crc = 0;
    for (int i = 3; i >= 0; i--)
        crc = crc << 8 | p[kRecCrcAt + i];
    if (memcmp(p, kRecMagic, sizeof kRecMagic) != 0 || p[8] != kRecVersion || crc != crc32(p, kRecCrcAt) || p[9] < 1 ||
        p[9] > 3 || (p[10] != 1 && p[10] != 2) || p[13] > 1)
        return v;
    const char* const kinds[] = {"", "update", "reflash", "install"};
    v.record = true;
    v.kind = kinds[p[9]];
    v.state = p[10] == 2 ? "writing" : "armed";
    v.target = slot_letter(p[13]);
    v.sha = hex(p + 24, 32);
    return v;
}

}
