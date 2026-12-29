#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "playlog.h"

namespace fd {

class Persist;

constexpr bool kListenStats = false;
constexpr const char* kListenDir = "ident/stats";
constexpr const char* kListenOwn = "own.bin";
constexpr const char* kListenId = "id";
constexpr const char* kListenOld = "old-";
constexpr size_t kListenUnit = 16;
constexpr size_t kListenHead = 32;
constexpr size_t kListenUnitsMax = 256;
constexpr uint16_t kListenReader = 1;

enum class PlayOut : uint8_t { None, Jack, Line, Usb, Bluetooth };
enum class ListenKind : uint8_t { None = 0, Play = 1, Clock = 2, Gone = 3, Step = 4, Song = 64, Player = 65 };
enum class ListenTag : uint8_t {
    None, Title, Artist, OneArtist, Album, AlbumArtist, Genre, Year, TrackNo, Length, Service, Disc,
    Board = 32, Name = 33,
};

struct ListenWhen {
    bool timed = false, has_zone = false;
    PlayOut out = PlayOut::None;
    int32_t zone_s = 0;
    int64_t local_s = 0, boot_s = 0;
};

struct ListenPlay {
    PlayFrom from = PlayFrom::None;
    PlayOut out = PlayOut::None;
    bool counted = false, timed = false, has_zone = false;
    int8_t zone_q = 0;
    uint32_t start = 0, song = 0;
    uint16_t heard_s = 0;
};

struct ListenRec {
    ListenKind kind = ListenKind::None;
    uint32_t unit = 0;
    const uint8_t* p = nullptr;
    size_t n = 0;
};

struct ListenHead {
    uint64_t id = 0;
    uint32_t made = 0;
    uint16_t reader = 0;
};

bool listen_head(const uint8_t* p, size_t n, ListenHead& out);
bool listen_play(const ListenRec& r, ListenPlay& out);
uint32_t listen_u32(const ListenRec& r, size_t at);
uint64_t listen_u64(const ListenRec& r, size_t at);
void listen_fields(const ListenRec& r, const std::function<void(ListenTag, std::string_view)>& fn);
bool listen_scan(int fd, uint32_t from, uint32_t to, const std::function<bool(const ListenRec&)>& fn);

class ListenLog {
public:
    ListenLog();
    ~ListenLog();
    ListenLog(const ListenLog&) = delete;
    ListenLog& operator=(const ListenLog&) = delete;

    void attach(Persist* p, const std::string& data_dir, std::function<uint64_t()> unit);
    void set_name(const std::string& name) { name_ = name; }
    void put(const PlayHeard& h, const ListenWhen& w);
    void clock_set(int64_t boot_local_s, bool has_zone, int32_t zone_s, int64_t step_s, bool rezone);
    void clear();
    const std::string& dir() const { return dir_; }
    uint32_t rev() const { return rev_->load(); }
    bool any() const { return any_->load(); }

private:
    struct Store;
    void post(std::function<void(Store&)> fn);

    Persist* persist_ = nullptr;
    std::string dir_, name_;
    std::shared_ptr<Store> store_;
    std::shared_ptr<std::atomic<uint32_t>> rev_;
    std::shared_ptr<std::atomic<bool>> any_;
};

}
