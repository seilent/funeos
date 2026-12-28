#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace fd {

struct TagQuery {
    bool album = false;
    std::string title, artist, album_title;
    int64_t ms = 0;
    uint32_t songs = 0;
};

struct TagHit {
    std::string title, artist, album, album_artist, date, track, tracks, disc, discs, key;
    int64_t ms = 0;
    uint32_t songs = 0;
};

struct TagSong {
    int disc = 0, track = 0;
    std::string title, artist;
    int64_t ms = 0;
};

enum class TagFound : uint8_t { Off, Loading, Found, Nothing, NoNetwork, Failed };

struct TagFindView {
    TagFound state = TagFound::Off;
    uint32_t seq = 0;
    std::vector<TagHit> hits;
};

struct TagFindCalls {
    std::function<void(const TagQuery&)> search;
    std::function<void()> stop;
};

}
