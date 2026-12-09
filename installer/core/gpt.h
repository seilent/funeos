#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "stock.h"

namespace fd::inst {

constexpr uint32_t kSector = 512, kGptEntries = 128, kGptEntrySize = 128;
constexpr uint64_t kGptPrimarySectors = 34, kGptBackupSectors = 33, kRecordSectors = 134;

uint32_t crc32(const void* data, size_t n);

struct GptEntry {
    std::string name;
    uint64_t first = 0, last = 0;
    uint8_t guid[16] = {};
};

struct GptTable {
    uint64_t my_lba = 0, alternate = 0, first_usable = 0, last_usable = 0;
    uint8_t disk_guid[16] = {};
    std::vector<GptEntry> parts;
    const GptEntry* find(const std::string& name) const;
};

std::string gpt_parse(const std::string& primary, GptTable& out);
std::string gpt_stock_check(const GptTable& t, const StockModel& m);
std::string guid_text(const uint8_t* g);

}
