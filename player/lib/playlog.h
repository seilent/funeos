#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fd {

class Persist;

constexpr const char* kPlayLogFile = "playlog.bin";
constexpr const char* kPlayLogSide = ".svc";
constexpr const char* kPlayLogPhone = ".phone";
constexpr const char* kPlayLogOld = ".old";
constexpr const char* kPlayLogOlder = ".older";
constexpr size_t kPlayLogEntries = 1000;
constexpr size_t kPlayLogBytes = 256 * 1024;
constexpr size_t kPlayTextMax = 1024;
constexpr int64_t kPlayLogRetryMs = 30000;
constexpr int64_t kPlayLogRetryMaxMs = 600000;

struct PlayEntry {
    uint32_t seq = 0;
    bool timed = false, has_zone = false, live_seen = false, web = false;
    int64_t start_local_s = 0;
    int32_t zone_s = 0;
    uint32_t played_ms = 0, dur_ms = 0;
    uint64_t track = 0;
    uint16_t track_no = 0;
    std::string title, artist, album, album_artist, card;
    std::vector<std::string> artists, mbids;
    int64_t boot_open = -1;
    bool this_boot = false, placed = false;
    uint8_t place_flags = 0;
    uint32_t place_len = 0;
    uint64_t place_off = 0, place_hash = 0;
    uint32_t stamp = 0;
    std::string service, phone_address;
    uint64_t service_key = 0, phone_file = 0;
};

std::string play_text(const std::string& s);
std::string_view play_trim(std::string_view s);
std::vector<uint8_t> play_record(const PlayEntry& e);
bool play_parse(const uint8_t* p, size_t n, PlayEntry& e);

enum class PlayAck : uint8_t { Ok, BadValue, WrongLog };

struct PlayLogIo {
    std::function<ssize_t(int, const void*, size_t)> write;
    std::function<bool(const std::string&, const std::vector<uint8_t>&)> rewrite;
};

class PlayLog {
public:
    PlayLog();
    ~PlayLog();
    PlayLog(const PlayLog&) = delete;
    PlayLog& operator=(const PlayLog&) = delete;

    void attach(Persist* p, const std::string& path, const char* name = "play log");
    void set_io(PlayLogIo io) { io_ = std::move(io); }
    void set_caps(size_t entries, size_t bytes)
    {
        cap_entries_ = entries;
        cap_bytes_ = bytes;
    }
    void load();
    uint32_t append(PlayEntry e);
    void tick(int64_t now);
    int64_t due(int64_t now) const;
    bool retrying(int64_t now) const { return retry_at_ >= 0 && now < retry_at_; }
    void clock_set(int64_t wall_s, int64_t boot_ms, bool has_zone, int32_t zone, int64_t step_s = 0);
    void zone(bool has, int32_t zone);
    bool has_zone() const { return zone_known_; }
    int32_t zone_s() const { return zone_; }

    uint64_t id() const { return id_; }
    size_t served_count() const;
    uint32_t durable() const { return durable_->load(); }
    bool served(const PlayEntry& e) const;
    uint32_t newest() const;
    uint32_t first() const;
    const std::deque<PlayEntry>& entries() const { return entries_; }
    std::deque<PlayEntry>& edit()
    {
        edits_++;
        return entries_;
    }
    void changed() { want_rewrite(); }
    uint32_t restamp()
    {
        want_rewrite();
        return ++gen_;
    }
    bool pending() const { return want_ || dirty_->load(); }
    PlayAck ack(uint64_t log, uint32_t up_to);
    void drop(const std::vector<uint32_t>& seqs);
    const std::vector<uint8_t>& meta() const { return meta_; }
    void set_meta(std::vector<uint8_t> m);
    size_t file_bytes() const { return bytes_; }
    bool rewriting() const { return job_ != 0; }
    uint32_t stamp_gen() const { return gen_; }
    uint32_t landed() const { return landed_->load(); }

private:
    struct Disk {
        int64_t size = -1;
        bool old = false;
    };
    std::vector<uint8_t> header() const;
    std::vector<uint8_t> image(uint32_t& newest) const;
    std::vector<uint8_t> side() const;
    std::vector<uint8_t> phone_side() const;
    void load_side();
    void load_phone();
    void want_rewrite() { want_ = true; }
    void cap();
    bool new_log();

    Persist* persist_ = nullptr;
    std::string path_, name_ = "play log";
    PlayLogIo io_;
    size_t cap_entries_ = kPlayLogEntries, cap_bytes_ = kPlayLogBytes;
    uint64_t id_ = 0;
    uint32_t next_ = 1, gen_ = 0, edits_ = 0, step_from_ = 0;
    mutable uint32_t served_d_ = 0, served_l_ = 0, served_edits_ = 0;
    mutable size_t served_n_ = 0;
    mutable bool served_ok_ = false;
    bool zone_known_ = false;
    int32_t zone_ = 0;
    std::vector<uint8_t> meta_;
    std::deque<PlayEntry> entries_;
    size_t bytes_ = 0;
    bool want_ = false, failing_ = false;
    uint64_t job_ = 0;
    int64_t retry_at_ = -1, retry_ms_ = kPlayLogRetryMs;
    std::shared_ptr<Disk> disk_;
    std::shared_ptr<std::atomic<uint32_t>> durable_, landed_;
    std::shared_ptr<std::atomic<bool>> dirty_, ok_, side_bad_, phone_bad_;
};

struct PlayEdge {
    enum Kind : uint8_t { Started, Seek, Ended };
    Kind kind = Started;
    uint32_t key = 0;
    int64_t pos_ms = 0, boot_ms = 0;
    uint32_t stream = 0;
    bool fresh = false;
};

struct PlaySample {
    int64_t boot_ms = 0, pos_ms = 0, dur_ms = 0;
    uint32_t key = 0;
    uint64_t track = 0;
    bool playing = false, held = false, local = true, live = false, seek = false, audible = true;
};

inline bool play_len_ok(int64_t dur) { return dur > 30000; }
inline int64_t play_rule_ms(int64_t dur) { return std::min<int64_t>(dur / 2, 240000); }

constexpr int64_t kPlayTotalSlackMs = 1000;

enum class PlayFrom : uint8_t { None, Card, Internal, Phone, Service, Receiver, Browser };

constexpr uint32_t kPlayHeardMs = 5000;

struct PlaySong {
    uint64_t id = 0;
    PlayFrom from = PlayFrom::None;
    uint16_t year = 0, track_no = 0, disc_no = 0;
    uint32_t dur_ms = 0;
    std::string title, artist, album, album_artist, genre, service;
    std::vector<std::string> artists;
};

struct PlayHeard {
    PlaySong song;
    uint32_t ms = 0;
    bool counted = false;
    int64_t boot_open = -1;
};

struct PlayCarry {
    uint64_t track = 0;
    uint32_t played = 0, heard = 0, key = 0, put = 0;
    bool crossed = false, put_count = false;
    int64_t boot_open = -1, linked = 0;
    PlayEntry entry;
};

class PlayTracker {
public:
    explicit PlayTracker(bool total = false) : total_(total) {}
    void edge(const PlayEdge& e);
    void sample(const PlaySample& s);
    int64_t due(int64_t now) const;
    bool open() const { return open_; }
    bool need_text() const { return open_ && need_text_; }
    PlayEntry& text()
    {
        need_text_ = false;
        return entry_;
    }
    std::vector<PlayEntry> take() { return std::exchange(done_, {}); }
    bool need_song() const { return open_ && track_ && song_.from == PlayFrom::None; }
    void set_song(PlaySong s) { song_ = std::move(s); }
    std::vector<PlayHeard> take_heard() { return std::exchange(heard_done_, {}); }
    void close();
    bool carry(uint64_t track, PlayCarry& out);
    void arm(PlayCarry c, bool join);
    void arm_key(uint32_t key)
    {
        if (arm_.track)
            arm_.key = key;
    }
    bool disarm(PlayCarry& out);

private:
    void start(uint32_t key, uint64_t track, int64_t pos, int64_t boot);
    void adopt(uint32_t key, uint64_t track);
    void add(int64_t pos, int64_t boot, bool live, bool audible);
    void cross(int64_t pos, bool live);
    void put_heard();
    void tail(int64_t ms);

    bool open_ = false, crossed_ = false, counting_ = false, ended_ = false, put_count_ = false, rebase_ = false, seek_ = false, need_text_ = false;
    bool live_ = false, total_ = false, audible_ = true;
    uint32_t key_ = 0, played_ = 0, heard_ = 0, put_ms_ = 0;
    uint64_t track_ = 0;
    int64_t boot_open_ = -1, pos_ = 0, boot_ = 0, dur_ = 0, linked_ = 0, ran_ = 0, tail_ = 0;
    PlayEntry entry_;
    std::vector<PlayEntry> done_;
    PlaySong song_;
    std::vector<PlayHeard> heard_done_;
    PlayCarry arm_;
};

struct RxSample {
    int64_t mono_ms = 0, boot_ms = 0, dur_ms = 0, pos_ms = -1;
    std::string_view device, name, title, artist, album;
    bool present = false, active = false, playing = false, audible = true;
};

struct RxPlay {
    PlayEntry entry;
    std::string name;
};

struct RxHeard {
    PlayHeard heard;
    std::string name;
};

class RxPlays {
public:
    void sample(const RxSample& s);
    void end()
    {
        close();
        left_ = false;
    }
    int64_t due(int64_t now) const;
    std::vector<RxPlay> take() { return std::exchange(done_, {}); }
    std::vector<RxHeard> take_heard() { return std::exchange(heard_done_, {}); }

private:
    bool same(const RxSample& s, std::string_view title, std::string_view artist) const;
    bool back(const RxSample& s) const;
    bool repeat(const RxSample& s) const;
    void start(const RxSample& s, std::string_view title, std::string_view artist);
    void cross();
    void close();

    bool open_ = false, crossed_ = false, counting_ = false, left_ = false;
    std::string device_, name_, title_, artist_, album_;
    uint32_t played_ = 0;
    int64_t dur_ = 0, pos_ = -1, mono_ = 0, boot_open_ = -1, left_boot_ = 0;
    std::vector<RxPlay> done_;
    std::vector<RxHeard> heard_done_;
};

}
