#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fd {

constexpr size_t kLrcCap = 64u << 10;

enum class LrcHave : uint8_t { None, Synced, Plain };
enum class LrcSource : uint8_t { None, Beside, Tag, Store };

struct LrcLine {
    int64_t ms = 0;
    std::string text;
};

struct Lyrics {
    uint32_t track = 0xFFFFFFFFu;
    std::string path;
    std::vector<LrcLine> lines;
    std::vector<std::string> plain;
    bool pending = false;
};

struct LyricsFound {
    std::vector<LrcLine> lines;
    std::vector<std::string> plain;
    LrcSource source = LrcSource::None;
};

std::string lrc_path(const std::string& audio);
std::vector<LrcLine> lrc_parse(const uint8_t* p, size_t n, std::vector<std::string>* plain = nullptr);
int lrc_at(const std::vector<LrcLine>& lines, int64_t ms);

}
