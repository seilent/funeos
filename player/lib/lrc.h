#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace fd {

constexpr size_t kLrcCap = 64u << 10;
constexpr size_t kLrcLineMax = 4096;
constexpr int64_t kLrcWakeSlackMs = 25;

enum class LrcHave : uint8_t { None, Synced, Plain };
enum class LrcSource : uint8_t { None, Beside, Tag, Store };

struct LrcWord {
    uint32_t byte = 0;
    int32_t ms = 0;
};

struct LrcLine {
    int64_t ms = 0;
    std::string text;
    std::vector<LrcWord> words;
    int32_t end_ms = -1;
};

struct Lyrics {
    uint32_t track = 0xFFFFFFFFu;
    std::string path;
    std::vector<LrcLine> src, lines;
    std::vector<std::string> plain;
    uint32_t crc = 0;
    int32_t offset_ms = 0;
    bool pending = false;
    bool span = false;
    bool unread = false;
    bool timed = false;
};

struct LyricsFound {
    std::vector<LrcLine> lines;
    std::vector<std::string> plain;
    LrcSource source = LrcSource::None;
    bool span = false;
};

std::string lrc_path(const std::string& audio);
std::vector<LrcLine> lrc_parse(const uint8_t* p, size_t n, std::vector<std::string>* plain = nullptr);
int lrc_at(const std::vector<LrcLine>& lines, int64_t ms);
int64_t lrc_due(const std::vector<LrcLine>& lines, int64_t pos, int64_t seen_at, int64_t now);
LrcHave lrc_have(const std::vector<LrcLine>& lines, const std::vector<std::string>& plain);
std::string_view lrc_cut(std::string_view text);
std::vector<LrcLine> lyrics_shift(const std::vector<LrcLine>& lines, int64_t ms);
std::vector<LrcLine> lyrics_span(const std::vector<LrcLine>& lines, int64_t begin, int64_t end);
uint32_t lyrics_crc(const std::vector<LrcLine>& lines, const std::vector<std::string>& plain);

}
