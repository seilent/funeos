#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "took.h"

namespace fd {

struct ArtIn {
    LogEntry entry;
    std::shared_ptr<const std::string> data;
    uint64_t card = 0, internal = 0, under = 0;
    bool want = false, area = false, copied = false;
    uint32_t copy_crc = 0;
    uint64_t copy_size = 0;
    std::string copy_to, copy_text, copy_from;
    std::vector<uint8_t> made;
    Took took;
};

struct TakeMine {
    LogEntry entry;
    bool known = false, live = false, fetched = false, own = false;
};

struct TakeOwed {
    uint64_t scope = 0;
    LogEntry entry;
    bool own = false;
};

std::vector<std::string> art_store_rels(LogKind kind, uint64_t key, const std::string& name, bool area);
std::string lyric_copy_name(const std::string& rel);
std::string photo_copy_name(const std::string& artist);

}
