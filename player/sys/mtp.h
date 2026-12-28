#pragma once
#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <set>
#include <string>
#include <sys/types.h>
#include <vector>

#include "../core/monocond.h"
#include "../lib/hold.h"
#include "../lib/m3u.h"
#include "sd.h"

namespace fd {

constexpr int kBatchQuietMs = 2000;
constexpr size_t kBatchMax = 4096;
constexpr uint32_t kMovesMax = 8192;

struct MtpPaths {
    std::string root, gadget, ffs, ffs_mount, mounts, dir, conf, pidfile, bin, meminfo, proc, mount, area, data, node, node_sys;
    static MtpPaths at(const std::string& root, const std::string& run_dir, const std::string& data_dir);
};

struct MtpEnd {
    bool eq = false, art = false, unexpected = false;
};

struct MtpExit {
    bool expected = false, ready = false;
    std::string why;
};

class CardGate {
public:
    bool begin(int timeout_ms, const std::string& who);
    void end();
    bool want() const;
    void grant();
    void live(bool on);

private:
    mutable std::mutex mu_;
    MonoCond cv_;
    bool live_ = false;
    int want_ = 0;
    uint64_t asked_ = 0, granted_ = 0;
};

class Mtp {
public:
    Mtp(const MtpPaths& p, SysOps& ops);
    ~Mtp();
    Mtp(const Mtp&) = delete;
    Mtp& operator=(const Mtp&) = delete;

    bool running() const { return pid_ > 0; }
    bool ready() const { return ready_; }
    bool stopping() const { return stopping_; }
    pid_t pid() const { return pid_; }
    int start(int64_t now, const std::string& serial, const std::string& card_dir);
    void stop(int64_t now, int kill_ms);
    void poll(int64_t now);
    bool take_exit(MtpExit& x);
    void card(bool mounted, bool ro, const std::string& card_dir);
    void hold(HoldKind k, int64_t now);
    bool held() const;
    void resume();
    bool holding() const { return holding_; }
    void card_out();
    bool area() const { return area_ok_; }
    bool area_bound() const;
    bool make_area();
    void sweep(const std::string& card_dir) const;
    bool take_batch(int64_t now, std::vector<std::string>& paths, bool& all);
    bool take_moves(std::vector<M3uMove>& moves);
    uint32_t moving() const { return pairs_; }
    bool take_area(int64_t now, std::vector<M3uMove>& moves);
    void followed() { pairs_ = 0; }
    void area_followed() { area_pairs_ = 0; }
    uint32_t area_moving() const { return area_pairs_; }
    bool quiet(int64_t now) const;
    void list_written(const std::string& path);
    bool take_end(MtpEnd& e);
    bool take_art();
    int64_t next_at(int64_t now) const;
    void off(int64_t bound_ms);
    void unmount();
    void remove();
    CardGate& gate() { return gate_; }
    const std::string& last_sent() const { return sent_; }
    bool left();

private:
    void line(const std::string& l, int64_t now);
    void send(const std::string& l);
    void change(const std::string& path);
    void batch(const std::string& path);
    void moved(const std::string& from, const std::string& to);
    void wrote(const std::string& path, bool gone);
    static void refill(std::vector<M3uMove>& moves, std::set<size_t>& refilled, const std::string& rel, bool gone,
                       bool fold);
    void read_lines(int64_t now);
    void close_fd();
    void sync_store();
    void sync_floor();
    std::vector<pid_t> uid_pids() const;
    bool on_card(pid_t pid) const;
    void kill_strays();
    int own_node() const;
    bool pending() const { return !batch_.empty() || batch_all_; }
    int area_dir(int at, const std::string& path, dev_t dev) const;
    void sweep_at(int dfd) const;

    MtpPaths p_;
    uint64_t floor_kib_ = 0;
    SysOps& ops_;
    CardGate gate_;
    pid_t pid_ = 0;
    std::vector<pid_t> killed_;
    int fd_ = -1;
    std::string buf_, sent_, card_dir_, part_sent_;
    bool ready_ = false, stopping_ = false, failed_ = false, holding_ = false;
    bool area_ok_ = false, area_on_ = false;
    std::string why_;
    bool card_mounted_ = false, card_ro_ = false;
    bool store_on_ = false, unmounted_ = false;
    bool card_ro_sent_ = false, gate_sent_ = false, ro_acked_ = false;
    int busy_ = 0, busy_after_ = -1;
    int64_t start_at_ = -1, kill_at_ = -1, hold_close_at_ = -1, hold_kill_at_ = -1;
    bool exited_ = false, more_ = false, batch_all_ = false;
    MtpExit exit_;
    std::vector<std::string> batch_;
    std::vector<M3uMove> moves_, area_moves_;
    std::set<size_t> refilled_, area_refilled_;
    std::atomic<uint32_t> pairs_{0}, area_pairs_{0};
    bool over_ = false, area_over_ = false;
    int64_t batch_first_ = -1, batch_last_ = -1, host_at_ = -1;
    bool touched_eq_ = false, touched_art_ = false, art_new_ = false;
    std::deque<MtpEnd> ends_;
};

}
