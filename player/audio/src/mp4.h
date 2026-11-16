#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "seekidx.h"
#include "source.h"

namespace fa {

constexpr uint32_t kMp4RunsInRam = 4096;
constexpr uint32_t kMp4Window = 4096;
constexpr uint32_t kMp4StreamWindow = 64 << 10;

struct Mp4Run {
    uint32_t a = 0, b = 0;
};

struct Mp4Table {
    uint64_t at = 0;
    uint32_t count = 0;
    uint32_t fixed = 0;
    bool wide = false;
};

struct Mp4Info {
    uint32_t codec = 0;
    uint32_t movie_timescale = 0;
    uint32_t timescale = 0;
    std::vector<uint8_t> config;
    uint64_t total = 0;
    uint64_t duration = 0;
    bool has_elst = false;
    int64_t elst_media_time = -1;
    uint64_t elst_duration = 0;
    bool has_smpb = false;
    uint32_t smpb_priming = 0;
    uint32_t smpb_padding = 0;
    uint64_t smpb_length = 0;
    bool local = false;
    Mp4Table stts, stsc, stsz, chunks;
    std::vector<Mp4Run> stts_runs, stsc_runs;
    std::vector<uint16_t> sizes16;
    std::vector<uint32_t> sizes32, chunks32;
    std::vector<uint64_t> chunks64;
};

constexpr uint32_t fourcc(const char* s)
{
    return uint32_t(uint8_t(s[0])) << 24 | uint32_t(uint8_t(s[1])) << 16 | uint32_t(uint8_t(s[2])) << 8 |
           uint8_t(s[3]);
}

bool mp4_parse(Source* src, Mp4Info& info, std::string& err);
void set_mp4_stream_kb(uint32_t kb);
void mp4_trim(const Mp4Info& info, uint64_t& skip, uint64_t& length);

class Mp4Samples {
public:
    bool open(Source* src, const Mp4Info& info, Mp4Points* pts, std::string& err);
    uint32_t count() const { return count_; }
    uint64_t total() const { return total_; }
    bool sample_at(uint64_t t, uint32_t& idx, uint64_t& start);
    uint32_t delta_of(uint32_t idx);
    bool seek(uint32_t idx);
    bool next(uint64_t& off, uint32_t& size);
    uint32_t pos() const { return n_; }

private:
    struct Win {
        uint64_t base = 0;
        uint32_t esz = 4, count = 0, lo = 0, n = 0;
        std::vector<uint8_t> buf;
    };
    const uint8_t* entry(Win& w, uint32_t i);
    bool size_of(uint32_t i, uint32_t& size);
    bool chunk_at(uint32_t c, uint64_t& off);
    bool stts_entry(uint32_t j, Mp4Run& r);
    bool stsc_entry(uint32_t j, Mp4Run& r);
    bool stts_from(uint64_t t, bool by_time, uint32_t& j, uint32_t& s, uint64_t& tm);
    bool run_of(uint32_t idx, uint32_t& j, uint32_t& first);
    bool load_run(uint32_t j, uint32_t first);
    void keep_point(uint32_t idx, uint64_t off);
    void ram_points();
    size_t point_bytes() const;

    Source* src_ = nullptr;
    StreamSource* stream_ = nullptr;
    std::shared_ptr<StreamSource> side_;
    const Mp4Info* info_ = nullptr;
    Mp4Points* pts_ = nullptr;
    Win sz_, ch_, tt_, sc_;
    uint32_t count_ = 0, chunks_ = 0;
    uint64_t total_ = 0;
    std::vector<uint32_t> run_first_;
    uint32_t n_ = 0, c_ = 0, cs_ = 0, ce_ = 0;
    uint32_t run_ = 0, run_c_ = 0, run_s_ = 0, run_end_ = 0, per_ = 0;
    uint64_t off_ = 0;
};

}
