#pragma once
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include <strings.h>
#include <vector>

namespace fa {
class Source;
}

namespace fd {

enum class Format { None, Flac, Mp3, Mp4, Wav, Ape, Dsf, Dff, Ogg, Aiff, Caf, WavPack };
enum class ArtKind : uint8_t { None, Jpeg, Png, Ogg };
enum class Codec : uint8_t { None, Flac, Alac, Mp3, Aac, Wav, Ape, Dsf, Dff, Vorbis, Opus, WavPack, Aiff, Caf };

constexpr int16_t kNoGain = INT16_MIN;
constexpr int kPeakOne = 1 << 14;

struct ArtRef {
    ArtKind kind = ArtKind::None;
    uint64_t off = 0;
    uint32_t len = 0;
};

constexpr size_t kChapterCap = 1024;
constexpr size_t kChapterTitleCap = 256;
constexpr size_t kMbidCap = 16;

struct Chapter {
    uint32_t start_ms = 0;
    std::string title;
};

struct RawTags {
    std::string title, artist, album, album_artist, genre, date, track, tracks, disc, discs;
};

struct Tags {
    std::string title, album, album_artist, genre;
    std::vector<std::string> artists, mbids;
    int track = 0, disc = 0, year = 0;
    bool compilation = false;
    uint32_t dur_ms = 0, rate = 0, walk_ms = 0;
    bool dur_est = false, walked = false;
    uint8_t depth = 0, channels = 0;
    Codec codec = Codec::None;
    int16_t track_gain = kNoGain, album_gain = kNoGain;
    uint16_t track_peak = 0, album_peak = 0;
    ArtRef art;
    std::string cue_text;
    std::vector<uint8_t> cue_block;
    std::vector<std::string> lyrics;
    std::string isrc;
    std::vector<Chapter> chapters;
    bool stik2 = false;
    std::string unplayable;
    RawTags* raw = nullptr;
};

inline Format format_ext(const char* name, bool books)
{
    const char* dot = strrchr(name, '.');
    if (!dot)
        return Format::None;
    dot++;
    if (strcasecmp(dot, "flac") == 0)
        return Format::Flac;
    if (strcasecmp(dot, "mp3") == 0)
        return Format::Mp3;
    if (strcasecmp(dot, "m4a") == 0 || strcasecmp(dot, "mp4") == 0 || (strcasecmp(dot, "m4b") == 0 && books))
        return Format::Mp4;
    if (strcasecmp(dot, "wav") == 0)
        return Format::Wav;
    if (strcasecmp(dot, "aif") == 0 || strcasecmp(dot, "aiff") == 0 || strcasecmp(dot, "aifc") == 0)
        return Format::Aiff;
    if (strcasecmp(dot, "caf") == 0)
        return Format::Caf;
    if (strcasecmp(dot, "ape") == 0)
        return Format::Ape;
    if (strcasecmp(dot, "wv") == 0)
        return Format::WavPack;
    if (strcasecmp(dot, "dsf") == 0)
        return Format::Dsf;
    if (strcasecmp(dot, "dff") == 0)
        return Format::Dff;
    if (strcasecmp(dot, "ogg") == 0 || strcasecmp(dot, "oga") == 0 || strcasecmp(dot, "opus") == 0)
        return Format::Ogg;
    return Format::None;
}

Format format_of(const char* name);
ArtKind art_kind_of(const uint8_t* head, size_t n);
bool read_tags(int fd, uint64_t size, Format f, Tags& out, int* err = nullptr, const std::atomic<bool>* stop = nullptr,
               bool* stopped = nullptr);
bool read_tags(fa::Source& src, uint64_t size, Format f, Tags& out, const std::atomic<bool>* stop = nullptr);
int tag_genre(const std::string& name);
constexpr uint32_t kMp3WalkCap = 64u << 20;
void set_mp3_walk_cap(uint32_t bytes);
constexpr size_t kTagLyricCap = 64u << 10;
std::vector<std::string> read_lyrics(int fd, uint64_t size, Format f, std::string* isrc = nullptr, int* err = nullptr);
std::vector<std::string> read_lyrics(fa::Source& src, uint64_t size, Format f, std::string* isrc = nullptr);
bool mpeg_sound(int fd, uint64_t size, uint64_t start, uint64_t end, bool whole = false);
bool ogg_picture(int fd, uint64_t size, std::vector<uint8_t>& out, int* err = nullptr,
                 const std::atomic<bool>* stop = nullptr, bool* stopped = nullptr);
int16_t parse_gain(const std::string& s);
uint16_t parse_peak(const std::string& s);
int parse_year(const std::string& s);
std::vector<std::string> split_artists(const std::vector<std::string>& values, const std::string& album_artist);

}
