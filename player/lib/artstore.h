#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fd {

constexpr size_t kArtMetaBytes = 256;

enum class PushCode : uint8_t { Ok, Crc, TooBig, BadValue, NoSpace, Busy, WriteError, Refused };

struct ImgHead {
    std::string name, mbid, source, credit;
    uint32_t total = 0, crc = 0;
    int w = 0, h = 0;
    bool wrong = false;
};

struct ArtistEntry {
    uint64_t key = 0;
    std::string name, mbid, source, credit;
    uint32_t crc = 0, size = 0;
    int64_t mtime = 0;
    bool wrong = false;
};

uint64_t artist_key(std::string_view name);
std::string cap_meta(const std::string& s);
bool jpeg_frame(const uint8_t* p, size_t n, int& w, int& h);

class ArtistStore {
public:
    ~ArtistStore() { close(); }
    void open(const std::string& art, int w, int h, uint32_t chunk, uint32_t max_bytes, uint64_t cap);
    void reset();
    void close();
    PushCode begin(const ImgHead& h, uint32_t& offset, uint32_t& prefix_crc);
    PushCode data(uint32_t offset, const uint8_t* p, size_t n);
    PushCode end(uint32_t crc);
    bool remove(const std::string& name);
    void touch(uint64_t key, int64_t now_s);
    bool pushing() const { return cur_ != 0; }
    const std::vector<ArtistEntry>& entries() const { return entries_; }
    std::vector<std::pair<uint64_t, uint32_t>> keys() const;
    std::string image_path(uint64_t key) const;
    std::string part_path(uint64_t key) const;
    uint64_t bytes() const;
    uint64_t cap() const { return cap_; }

private:
    struct Part {
        uint64_t key = 0, seq = 0;
        ImgHead head;
        uint32_t len = 0, crc = 0;
    };

    void rebuild();
    Part* part(uint64_t key);
    void drop_part(uint64_t key);
    void evict(uint64_t keep);
    bool cut(Part& p, uint32_t len);
    bool write_info(const ArtistEntry& e);

    std::string art_;
    int w_ = 0, h_ = 0;
    uint32_t chunk_ = 1, max_ = 0;
    uint64_t cap_ = 0, seq_ = 0, cur_ = 0;
    int fd_ = -1;
    std::vector<Part> parts_;
    std::vector<ArtistEntry> entries_;
};

}
