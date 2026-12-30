#pragma once
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <sys/resource.h>
#include <sys/types.h>

#include "blob.h"

namespace fd {

constexpr int64_t kReadReadyMs = 2000;
constexpr int64_t kReadIdleMs = 60000;
constexpr int64_t kReadRoomMs = 1000;
constexpr int64_t kReadYieldMs = 2000, kReadYieldStepMs = 20;
constexpr int64_t kReadReapMs[] = {10, 50, 250};
constexpr uint8_t kReadReapSteps = sizeof kReadReapMs / sizeof kReadReapMs[0];
constexpr size_t kReadStackBytes = 256u << 10;
constexpr size_t kReadAsSlackKb = 1024, kReadTouchKb = 128;
constexpr int kReadOpenNice = 10, kReadShelfNice = 19, kReadOom = 1000;

class ReadRoom {
public:
    void set_mem(std::function<bool(long&, long&)> mem, long gate_kb);
    bool take(long player_kb, long helper_kb, long resident_kb, ReadRole role, bool grow = false);
    void give(long kb);
    void shelf_gone();
    bool open_wait();
    void open_done();
    bool open_waits() const { return open_waits_; }

private:
    mutable std::mutex mu_;
    std::function<bool(long&, long&)> mem_;
    long gate_ = 0, held_ = 0;
    bool shelf_live_ = false, held_said_[2] = {};
    std::atomic<bool> open_waits_{false};
};

struct ReadBase {
    int exe = -1;
    bool root = false;
    std::string root_dir, run_dir;
    uint64_t map = 0, map_rw = 0, map_ro = 0;
    bool posture = false;
    ReadRoom room;
    std::mutex start_mu;
    bool started = false;
};

class ReadSpace {
public:
    static constexpr long kKb = board::kReadArenaKb, kFirstKb = std::min(kKb, 768L);

    explicit ReadSpace(ReadRoom& room) : room_(room) {}
    ~ReadSpace() { close(); }
    ReadSpace(const ReadSpace&) = delete;
    ReadSpace& operator=(const ReadSpace&) = delete;

    bool open();
    void close();
    Arena* arena() { return arena_.get(); }
    bool fits(size_t n) const { return arena_ && arena_->used() + n <= (size_t)held_ << 10; }
    bool grow(long helper_kb);
    void widen() { want_ = kKb; }
    void settle() { want_ = std::max(held_, kFirstKb); }
    bool whole() const { return want_ == kKb; }

private:
    friend class ReadOwner;

    ReadRoom& room_;
    std::unique_ptr<Arena> arena_;
    long want_ = kFirstKb, held_ = 0;
};

bool read_exe_hold(ReadBase& b);
#ifdef FD_ALSA
void read_start(ReadBase& b, const std::string& run_dir);
#endif
bool read_usable(const ReadBase& b);

struct ReadBook {
    int fd = -1;
    uint64_t size = 0, hash = 0;
    int64_t mtime = 0;
    dev_t dev = 0;
    ino_t ino = 0;
};

enum class ReadOpen : uint8_t { Ok, Absent, Changed, Refused, Io };

ReadOpen read_book_open(const std::string& path, uint64_t size, int64_t mtime, ReadBook& out, ReadWhy& why);
void read_book_close(ReadBook& b);

enum class ReadClass : uint8_t { None, Run, Time, Book };

const char* read_class_name(ReadClass c);

struct ReadResult {
    ReadKind kind = ReadKind::Ready;
    ReadClass cls = ReadClass::None;
    uint32_t spawn = 0;
    ReadReply reply{};
};

class ReadOwner {
public:
    ReadOwner(ReadRole role, ReadBase& base);
    ~ReadOwner();
    ReadOwner(const ReadOwner&) = delete;
    ReadOwner& operator=(const ReadOwner&) = delete;

    ReadClass spawn(const ReadBook& b, ReadSpace* space, int64_t now, bool full = false, bool wait = true);
    bool ask(ReadKind kind, uint32_t index, uint32_t cap, int64_t now);
    bool poll(int64_t now, ReadResult& out);
    void end();
    void fail();

    bool live() const { return pid_ > 0; }
    bool full() const { return full_; }
    bool ready() const { return state_ == State::Ready; }
    bool busy() const { return state_ == State::Busy; }
    bool room_held() const { return room_at_ >= 0; }
    bool no_room() const { return no_room_; }
    int ctl() const { return ctl_; }
    int log() const { return log_; }
    int payload() const { return memfd_; }
    uint32_t payload_size() const { return memfd_size_; }
    uint32_t seq() const { return seq_; }
    uint32_t spawns() const { return spawns_; }
    pid_t pid() const { return pid_; }
    int end_status() const { return end_status_; }
    int64_t next_at(int64_t now) const;
    long need_kb() const;
    long touched_kb() const;

private:
    enum class State : uint8_t { Idle, Starting, Ready, Busy, Ending };
    enum class End : uint8_t { None, Owner, Wall, Book, Run };

    uint64_t as_bytes() const;
    int cpu_limit(int64_t budget_ns);
    bool book_clean() const;
    int take(ReadReply& r);
    bool reply(const ReadReply& r, bool whole, int64_t now, ReadResult& out);
    void drain(bool flush);
    void log_line();
    void end_with(End why);
    void reap_now();
    ReadClass end_class(int st, const rusage& ru) const;
    void gone();
    void room_over();

    ReadRole role_;
    ReadBase& base_;
    State state_ = State::Idle;
    End end_ = End::None;
    pid_t pid_ = -1;
    int end_status_ = -1;
    int ctl_ = -1, log_ = -1, memfd_ = -1, book_fd_ = -1;
    uint32_t memfd_size_ = 0, seq_ = 0, cap_ = 0, spawns_ = 0, payloads_ = 0;
    ReadKind kind_ = ReadKind::Ready;
    uint64_t size_ = 0, book_hash_ = 0, cpu_ask_ = 0, hard_s_ = 0;
    int64_t budget_ = 0, ready_by_ = 0, wall_by_ = 0, idle_at_ = 0, room_at_ = -1, room_from_ = -1;
    long held_kb_ = 0;
    bool ready_seen_ = false, pending_ = false, killed_ = false, has_due_ = false;
    bool wall_slept_ = false, no_room_ = false, full_ = false;
    uint8_t reap_waits_ = 0;
    ReadResult due_{};
    std::string log_part_;
    int log_lines_ = 0, log_dropped_ = 0;
};

}
