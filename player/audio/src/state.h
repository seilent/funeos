#pragma once
#include <cstdint>
#include <string>
#include <sys/types.h>
#include <vector>
#include "queue.h"
#include "seekidx.h"

namespace fa {

struct PlayState {
    std::vector<std::string> paths;
    std::vector<Span> spans;
    std::vector<uint32_t> order;
    std::vector<std::string> origins;
    std::vector<uint16_t> entry_origin;
    uint32_t index = 0;
    uint64_t position = 0;
    uint32_t rate = 0;
    bool shuffle = false;
    Repeat repeat = Repeat::Off;
    bool playing = false;
    uint32_t rev = 0;
    int volume = -1;
    int gain = -1;
    int number = -1;
    int headset_volume = -1;
    int jack_volume = -1;
    bool headset_kept = false;
    uint32_t save = 0;
};

uint32_t crc32(const void* data, size_t n);
bool write_atomic(const std::string& path, const std::string& data, mode_t mode = 0644);
void clean_tmp(const std::string& dir);
std::vector<uint8_t> encode_queue(const PlayState& st);
std::vector<uint8_t> encode_queue(const PlayQueue& q);
bool decode_queue(const std::string& data, PlayState& st);
bool read_exact(const std::string& path, std::string& out);
std::string encode_state(const PlayState& st);
bool decode_state(const std::string& text, PlayState& st, uint32_t& queue_rev);
bool save_queue(const std::string& dir, const PlayState& st);
bool save_state(const std::string& dir, const PlayState& st, const char* name = "state.json");
bool load_state(const std::string& dir, PlayState& st, const char* name = "state.json");
bool load_volume(const std::string& dir, int& volume, int& gain, int* number = nullptr, int* headset = nullptr,
                 bool* headset_kept = nullptr, int* jack = nullptr);
std::string encode_phone(int n, int gain);
bool load_phone(const std::string& dir, int& n, int& gain);
bool file_key(const std::string& path, FileKey& key);
bool seekidx_get(const std::string& path, const FileKey& key, Mp3Index& out);
bool seekidx_put(const std::string& path, const std::vector<Mp3Index>& add, const std::vector<FileKey>& used,
                 uint64_t cap = kSeekIdxMax, mode_t mode = 0644);
bool seekidx_list(const std::string& path, std::vector<Mp3Index>& out);

}
