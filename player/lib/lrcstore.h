#pragma once
#include <cstdint>
#include <string>

namespace fd {

constexpr uint64_t kLrcStoreCap = 16u << 20;

enum class LrcCode : uint8_t { Ok, BadValue, NoSpace, ReadOnly, WriteError, Busy, Synced };

std::string lrc_store_dir(const std::string& root);
std::string lrc_store_path(const std::string& root, const std::string& rel);
LrcCode lrc_store_put(const std::string& root, const std::string& rel, const std::string& text, uint64_t cap,
                      int64_t now_s);
bool lrc_store_del(const std::string& root, const std::string& rel);
void lrc_store_evict(const std::string& root, uint64_t cap, const std::string& keep, int64_t now_s);

}
