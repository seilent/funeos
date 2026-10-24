#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fd {

constexpr size_t kArtMetaBytes = 256, kIndexCap = 4u << 20, kIndexEntries = 65536;
constexpr uint8_t kOriginLibrary = 1, kOriginPhone = 2;

struct ArtistKeys {
    std::vector<uint64_t> keep, old;
};

enum class PushCode : uint8_t { Ok, Crc, TooBig, BadValue, NoSpace, Busy, WriteError, Refused, NotFound };

struct ImgHead {
    std::string name, mbid, source, credit;
    uint32_t total = 0, crc = 0;
    int w = 0, h = 0;
    bool wrong = false;
    uint8_t origin = 0;
};

struct ArtistEntry {
    uint64_t key = 0;
    std::string name, mbid, source, credit;
    uint32_t crc = 0, size = 0;
    int64_t mtime = 0;
    bool wrong = false;
    uint8_t origin = 0;
};

uint64_t artist_key(std::string_view name);
std::string cap_meta(const std::string& s);
bool jpeg_frame(const uint8_t* p, size_t n, int& w, int& h);

struct ArtOptions {
    std::function<void(const std::atomic<bool>&)> on_dir;
    std::function<int(const std::string&)> fail_dir;
    std::function<void()> on_job;
    std::function<void()> on_walk;
    std::function<void()> on_decode;
    std::function<void()> on_stat;
    std::function<uint64_t(const std::string&)> file_size;
};

enum class Rebuild { Complete, Cut, Incomplete };

std::vector<uint8_t> index_bytes(const std::vector<ArtistEntry>& entries);
bool parse_index(const std::vector<uint8_t>& b, std::vector<ArtistEntry>& out);

class ArtistStore {
public:
    ~ArtistStore() { close(); }
    void open(const std::string& art, int w, int h, uint32_t chunk, uint32_t max_bytes, uint64_t cap);
    Rebuild reset(const std::atomic<bool>* stop = nullptr, const ArtOptions* o = nullptr);
    void close();
    void clear();
    const std::string& error() const { return error_; }
    PushCode begin(const ImgHead& h, uint32_t& offset, uint32_t& prefix_crc);
    PushCode data(uint32_t offset, const uint8_t* p, size_t n);
    PushCode end(uint32_t crc);
    bool remove(const std::string& name);
    bool tag(const std::string& name, uint8_t bits);
    uint8_t origin(uint64_t key) const;
    std::vector<ArtistEntry> listed() const;
    uint32_t prune(const std::vector<uint64_t>& keep, const std::vector<uint64_t>& old, uint64_t& bytes);
    bool origins_dirty() const { return origins_dirty_; }
    bool origins_due() const { return origins_dirty_ && !origins_failed_; }
    bool flush_origins();
    bool load_index();
    bool flush_index();
    bool index_dirty() const { return index_dirty_; }
    bool index_due() const { return index_dirty_ && !index_failed_; }
    std::string index_path() const;
    bool start_walk(const std::atomic<bool>* stop);
    bool walk_begin(const std::atomic<bool>* stop);
    bool walk_step(const std::atomic<bool>* stop, const ArtOptions* o);
    Rebuild walk_end(const std::atomic<bool>* stop);
    void walk_stop();
    bool walking() const { return walking_; }
    bool trusted() const { return trusted_; }
    bool drop(uint64_t key);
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

    void fail(int e, const std::string& path);
    Part* part(uint64_t key);
    void drop_part(uint64_t key);
    void evict(uint64_t keep);
    bool cut(Part& p, uint32_t len);
    bool write_info(const ArtistEntry& e);
    void add_origin(uint64_t key, uint8_t bits);
    void drop_origin(uint64_t key);
    void load_origins(bool all = false);

    std::string art_;
    int w_ = 0, h_ = 0;
    uint32_t chunk_ = 1, max_ = 0;
    uint64_t cap_ = 0, seq_ = 0, cur_ = 0;
    int fd_ = -1;
    std::vector<Part> parts_;
    std::vector<ArtistEntry> entries_;
    std::vector<std::pair<uint64_t, uint8_t>> origins_;
    bool origins_dirty_ = false, origins_failed_ = false;
    bool index_dirty_ = false, index_failed_ = false, walking_ = false, walk_cut_ = false, trusted_ = false;
    std::vector<std::string> walk_names_;
    size_t walk_at_ = 0;
    std::vector<ArtistEntry> found_;
    std::vector<uint64_t> touched_;
    std::string error_;
};

}
