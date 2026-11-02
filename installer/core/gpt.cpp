#include "gpt.h"

#include <cstdio>
#include <cstring>

namespace fd::inst {

namespace {

constexpr size_t kHeaderSize = 92;

uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

uint64_t le64(const uint8_t* p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }

bool zero(const uint8_t* p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (p[i])
            return false;
    return true;
}

}

uint32_t crc32(const void* data, size_t n)
{
    static uint32_t table[256];
    static bool made = false;
    if (!made) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        made = true;
    }
    const uint8_t* p = (const uint8_t*)data;
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; i++)
        c = table[(c ^ p[i]) & 0xff] ^ (c >> 8);
    return c ^ 0xffffffffu;
}

const GptEntry* GptTable::find(const std::string& name) const
{
    for (const GptEntry& e : parts)
        if (e.name == name)
            return &e;
    return nullptr;
}

std::string guid_text(const uint8_t* g)
{
    char b[40];
    snprintf(b, sizeof b, "%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X", le32(g), (unsigned)(g[4] | g[5] << 8),
             (unsigned)(g[6] | g[7] << 8), g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
    return b;
}

std::string gpt_parse(const std::string& primary, GptTable& out)
{
    out = GptTable();
    if (primary.size() != kGptPrimarySectors * kSector)
        return std::to_string(primary.size()) + " bytes, want " + std::to_string(kGptPrimarySectors * kSector);
    const uint8_t* d = (const uint8_t*)primary.data();
    if (d[510] != 0x55 || d[511] != 0xaa || d[450] != 0xee)
        return "no protective MBR";
    const uint8_t* h = d + kSector;
    if (memcmp(h, "EFI PART", 8) != 0 || le32(h + 12) != kHeaderSize)
        return "no GPT header at LBA 1";
    uint8_t c[kHeaderSize];
    memcpy(c, h, kHeaderSize);
    memset(c + 16, 0, 4);
    if (crc32(c, kHeaderSize) != le32(h + 16))
        return "header CRC";
    out.my_lba = le64(h + 24);
    out.alternate = le64(h + 32);
    out.first_usable = le64(h + 40);
    out.last_usable = le64(h + 48);
    memcpy(out.disk_guid, h + 56, 16);
    if (out.my_lba != 1 || le64(h + 72) != 2 || le32(h + 80) != kGptEntries || le32(h + 84) != kGptEntrySize)
        return "header layout";
    const uint8_t* e = d + 2 * kSector;
    if (crc32(e, kGptEntries * kGptEntrySize) != le32(h + 88))
        return "entry CRC";
    for (uint32_t i = 0; i < kGptEntries; i++) {
        const uint8_t* p = e + i * kGptEntrySize;
        if (zero(p, 16))
            continue;
        GptEntry g;
        memcpy(g.guid, p + 16, 16);
        g.first = le64(p + 32);
        g.last = le64(p + 40);
        for (size_t k = 56; k + 1 < kGptEntrySize; k += 2) {
            uint16_t ch = (uint16_t)(p[k] | p[k + 1] << 8);
            if (!ch)
                break;
            g.name += ch < 0x80 ? (char)ch : '?';
        }
        if (g.last < g.first || g.first < out.first_usable || g.last > out.last_usable)
            return "entry " + std::to_string(i + 1) + " " + g.name + " range";
        out.parts.push_back(g);
    }
    return out.parts.empty() ? "no entries" : "";
}

std::string gpt_stock_check(const GptTable& t, const StockModel& m)
{
    if (t.parts.size() != m.parts.size())
        return std::to_string(t.parts.size()) + " entries, the original table has " + std::to_string(m.parts.size());
    for (size_t i = 0; i < m.parts.size(); i++) {
        const GptEntry& e = t.parts[i];
        const StockPart& p = m.parts[i];
        if (e.name != p.name)
            return "entry " + std::to_string(i + 1) + " is " + e.name + ", want " + p.name;
        if (e.first != p.start)
            return "entry " + std::to_string(i + 1) + " " + e.name + " starts at " + std::to_string(e.first);
        if (e.name != "userdata" && e.last - e.first + 1 != p.size)
            return "entry " + std::to_string(i + 1) + " " + e.name + " is " + std::to_string(e.last - e.first + 1) +
                   " sectors, want " + std::to_string(p.size);
    }
    return "";
}

}
