#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <initializer_list>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../core/fx.h"
#include "../gfx/canvas.h"
#include "arena.h"
#include "lrc.h"
#include "tags.h"

namespace fd {

class Persist;

constexpr size_t kArtArena = 4u << 20;
constexpr size_t kArtCoefCap = (13u << 20) / 4;
constexpr int kArtMaxWidth = 8192;
constexpr int kThumbSizes[] = {px(tok::tileL), px(tok::qpTile), px(tok::npArt), px(tok::saverArt), px(tok::tileS)};
constexpr int kThumbCount = (int)(sizeof kThumbSizes / sizeof kThumbSizes[0]);

enum class ArtStatus { Ok, Capped, Failed };

struct ArtSource {
    uint64_t id = 0;
    std::string path;
    uint32_t off = 0, len = 0;
    ArtKind kind = ArtKind::None;
    int64_t mtime = 0, size = 0;
};

struct Thumbs {
    uint32_t want = ~0u;
    int px[kThumbCount] = {};
    std::vector<uint32_t> mem[kThumbCount];
    long anon_kb = 0;
    size_t arena_peak = 0;
    int64_t read_ns = 0, scale_ns = 0;
};

ArtStatus decode_art(int fd, uint64_t off, uint64_t len, ArtKind kind, Arena& arena, Thumbs& out, std::string* why);
ArtStatus decode_art_mem(const uint8_t* p, size_t n, Arena& arena, Thumbs& out, std::string* why);

std::string thumb_path(const std::string& root, int px, uint64_t id);
std::vector<uint8_t> thumb_encode(const ArtSource& s, int px, const std::vector<uint32_t>& mem);
bool thumb_decode(const std::vector<uint8_t>& b, const ArtSource& s, int px, Image& out);
uint64_t art_id(const std::string& path, uint32_t off);

struct ArtResult {
    uint64_t id = 0;
    int px = 0;
    bool ok = false;
    Image img;
};

struct FileRead {
    std::string path;
    int status = 0;
    std::vector<uint8_t> bytes;
    std::vector<LrcLine> lines;
};

class ArtService {
public:
    ~ArtService();
    bool start(const std::string& cache_root, const std::string& data_dir, Persist* persist,
               const std::atomic<bool>* hold);
    bool start_sync(const std::string& cache_root, const std::string& data_dir);
    void stop();
    void request(const ArtSource& s, int px);
    void clear_requests();
    void hold(bool on);
    int event_fd() const { return efd_; }
    bool take(ArtResult& r);
    void fetch(const std::string& path);
    void fetch_lyrics(const std::string& path);
    bool running() const { return th_.joinable(); }
    bool take_file(FileRead& out);
    uint32_t decoded() const { return decoded_.load(); }
    long peak_anon_kb() const { return peak_anon_.load(); }

private:
    struct Job {
        ArtSource src;
        int px;
    };
    struct Read {
        std::string path;
        bool lrc;
    };
    struct Bad {
        uint64_t id;
        int64_t mtime, size;
    };
    struct Timing {
        uint32_t n = 0;
        int64_t from = 0, sum[7] = {}, max[7] = {};
    };
    void run();
    void work(const Job& j);
    bool try_hit(const Job& j, int64_t t0);
    bool is_bad(const ArtSource& s) const;
    void mark_bad(const ArtSource& s);
    bool write_inflight(const ArtSource& s);
    void clear_inflight();
    void recover();
    void post(ArtResult r);
    void time_job(Timing& t, int64_t start, std::initializer_list<int64_t> parts);
    void log_timing(int64_t now, bool all);

    std::string root_, data_;
    Persist* persist_ = nullptr;
    const std::atomic<bool>* hold_ = nullptr;
    Arena arena_;
    std::thread th_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Job> jobs_, deferred_;
    std::deque<ArtResult> done_;
    std::deque<Read> reads_;
    std::deque<FileRead> read_done_;
    std::vector<Bad> bad_;
    bool quit_ = false, sync_ = false, held_ = false, busy_ = false;
    int efd_ = -1;
    std::atomic<uint32_t> decoded_{0};
    std::atomic<long> peak_anon_{0};
    Timing hits_, misses_, fails_;
};

}
