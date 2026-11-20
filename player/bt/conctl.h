#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <sys/types.h>

#include "../con/trust.h"

namespace fd {

constexpr int64_t kConRateMs = 60000;
constexpr int kConRate = 5;
constexpr int64_t kConArmMs = 5000;
constexpr int64_t kConConnectMs = 10000;
constexpr int64_t kConLingerMs = 3000;
constexpr int64_t kConStopMs = 10000;

const char* con_build_tag();
int con_probe_bind(const std::string& addr, int channel);
bool con_close_fds(const char* dir, int lowest, int keep);

struct ConSpawn {
    int helper = -1, sock = -1, status_w = -1;
    bool dev = false;
};

struct ConCfg {
    std::string root;
    bool build = false;
    uint32_t seq = 0;
    uid_t uid = 0;
    std::function<pid_t(const ConSpawn&)> spawn;
    std::function<int(pid_t, int*)> reap;
};

class ConCtl {
public:
    explicit ConCtl(const ConCfg& cfg);
    ~ConCtl();
    ConCtl(const ConCtl&) = delete;
    ConCtl& operator=(const ConCtl&) = delete;

    void start(int64_t now);
    void accept(int sock, const std::string& addr, int64_t now);
    void denied(const std::string& addr, const char* reason, int64_t now);
    void on_status(int64_t now);
    void tick(int64_t now);
    int64_t next_at() const;
    void stop();

    int status_fd() const { return status_; }
    size_t deny_count() const { return deny_.size(); }
    bool live() const { return pid_ > 0; }
    bool started() const { return byte_; }
    bool armed() const { return arm_.armed(); }
    const con::Arm& arm() const { return arm_; }
    bool working(int64_t now, bool connecting) const;
    bool holds_idle(int64_t now) const;

private:
    con::Paths paths() const;
    void read_arm(int64_t now);
    void refuse(int sock, const std::string& addr, const char* reason);
    void reap_child(int64_t now);
    bool locked(const std::string& addr, int64_t now) const;
    void note_mac(int64_t now);

    ConCfg cfg_;
    con::Arm arm_;
    int64_t arm_at_ = -1000000;
    pid_t pid_ = -1;
    int status_ = -1;
    std::string addr_;
    bool dev_ = false, byte_ = false, running_ = false, done_ = false;
    int64_t spawn_at_ = -1, run_at_ = -1, exit_at_ = -1;
    std::deque<int64_t> rate_;
    std::map<std::string, std::pair<int, int64_t>> lock_;
    std::map<std::string, std::pair<int, int64_t>> deny_;
};

}
