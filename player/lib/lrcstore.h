#pragma once
#include <cstdint>
#include <string>

namespace fd {

constexpr uint64_t kLrcStoreCap = 16u << 20;

enum class LrcCode : uint8_t { Ok, BadValue, NoSpace, ReadOnly, WriteError, Busy, Synced, TooBig, Syllable, Crc, Own };

std::string lrc_store_dir(const std::string& dir);
std::string lrc_store_path(const std::string& dir, const std::string& rel);
LrcCode lrc_store_put(const std::string& dir, const std::string& rel, const std::string& text, uint64_t cap,
                      int64_t now_s);
LrcCode lrc_store_del(const std::string& dir, const std::string& rel);
void lrc_store_evict(const std::string& dir, uint64_t cap, const std::string& keep, int64_t now_s);

}
