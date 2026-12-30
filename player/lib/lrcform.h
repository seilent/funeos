#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <strings.h>

#include "lrc.h"

namespace fd {

constexpr const char* kLyricExt[] = {".lrc", ".ttml", ".yrc", ".qrc"};
constexpr int kLyricLrc = 0, kLyricTtml = 1, kLyricYrc = 2, kLyricQrc = 3, kLyricExts = 4;
constexpr size_t kLyricFileCap = 256u << 10;

inline int lyric_ext(std::string_view name)
{
    size_t dot = name.rfind('.');
    if (dot == std::string_view::npos || dot == 0 || name[dot - 1] == '/')
        return -1;
    for (int k = 0; k < kLyricExts; k++)
        if (std::string_view e = kLyricExt[k];
            name.size() - dot == e.size() && strncasecmp(name.data() + dot, e.data(), e.size()) == 0)
            return k;
    return -1;
}

inline std::string lyric_path(const std::string& lrc, int k) { return lrc.substr(0, lrc.size() - 4) + kLyricExt[k]; }

struct LyricsBeside {
    std::vector<LrcLine> lines;
    std::vector<std::string> plain;
    bool words = false, cut = false;
};

bool lyric_words(const std::vector<LrcLine>& lines);
bool lyric_text(int form, const uint8_t* p, size_t n, std::string& lrc, bool* cut);
LyricsBeside lyrics_beside(const std::string& lrc, bool any, uint64_t id);

}
