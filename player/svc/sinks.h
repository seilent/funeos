#pragma once
#include <cstdint>
#include <string>

#include "../lib/lrcstore.h"

namespace fd {

constexpr uint64_t kSvcLyricsCap = 2u << 20;

std::string svc_sink_dir(const std::string& card_dir, const std::string& id);
std::string svc_lyrics_path(const std::string& card_dir, const std::string& id, uint64_t key);
LrcCode svc_lyrics_put(const std::string& card_dir, const std::string& id, uint64_t key, const std::string& text,
                       int64_t now_s);

}
