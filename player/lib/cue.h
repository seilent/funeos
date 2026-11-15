#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "tags.h"

namespace fd {

constexpr size_t kCueCap = 256u << 10;

struct CueTrack {
    int number = 0;
    uint32_t begin_ms = 0, end_ms = 0;
    std::string title, performer;
    int16_t gain = kNoGain;
    uint16_t peak = 0;
};

struct CueSheet {
    std::string file, title, performer, genre;
    int year = 0, disc = 0, files = 0;
    int16_t album_gain = kNoGain;
    uint16_t album_peak = 0;
    std::vector<CueTrack> tracks;
};

bool parse_cue(const uint8_t* p, size_t n, CueSheet& out);
bool parse_cue_block(const uint8_t* p, size_t n, uint32_t rate, CueSheet& out);
bool chapter_cue(const std::vector<Chapter>& chapters, uint32_t dur_ms, CueSheet& out);

}
