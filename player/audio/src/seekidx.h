#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fa {

constexpr uint32_t kMp3IndexEvery = 1024;
constexpr uint64_t kSeekIdxMax = 1u << 20;
inline constexpr char kSeekIdxFile[] = "seekidx.bin";

struct FileKey {
    std::string path;
    int64_t size = -1;
    int64_t mtime = 0;
    bool operator==(const FileKey& o) const { return size == o.size && mtime == o.mtime && path == o.path; }
    bool operator!=(const FileKey& o) const { return !(*this == o); }
};

struct Mp3Index {
    FileKey key;
    uint64_t frames = 0;
    bool whole = false;
    bool rebuilt = false;
    std::vector<uint64_t> at;
};

struct Mp4Points {
    uint32_t samples = 0, stts_n = 0, stsc_n = 0;
    bool have_total = false;
    uint64_t total = 0;
    std::vector<std::pair<uint32_t, uint64_t>> stts;
    std::vector<uint32_t> stsc;
    std::vector<std::pair<uint32_t, uint64_t>> big;
};

struct SeekData {
    Mp4Points mp4;
    Mp3Index mp3;
    uint64_t mp3_posted = 0;
};

}
