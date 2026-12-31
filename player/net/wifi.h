#pragma once
#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <thread>
#include <vector>

#include "../board/board.h"
#include "wpactl.h"

namespace fd {

enum class WifiScan : uint8_t { Idle, Scanning, Failed };
enum class WifiJoin : uint8_t { None, Connecting, WrongKey, Failed };
enum class WifiImport : uint8_t { None, Saved, Bad, Failed };

struct WifiNet {
    std::string ssid;
    WifiSec sec = WifiSec::Open;
    int level = 0, freq = 0, saved = -1;
    bool operator==(const WifiNet& o) const
    {
        return ssid == o.ssid && sec == o.sec && level == o.level && freq == o.freq && saved == o.saved;
    }
};

struct WifiModel {
    bool up = false, starting = false, lost = false, left = false;
    bool connected = false, no_address = false, only24 = false;
    WifiScan scan = WifiScan::Idle;
    std::vector<WifiNet> nets;
    std::vector<WpaNet> saved;
    int saved_count = 0, current = -1, freq = 0, signal = 0;
    std::string ssid, ip;
    WifiJoin join = WifiJoin::None;
    std::string join_ssid;
    WifiSec join_sec = WifiSec::Open;
    uint32_t join_seq = 0;
    WifiImport txt = WifiImport::None;
    int txt_seq = 0, txt_n = 0;
};

struct WifiCommand {
    enum Type { Hold, Scan, Join, Select, Disconnect, Forget, Import, Block, Screen } type = Scan;
    enum Reason : uint8_t { HoldPage = 1, HoldClient = 2 };
    uint8_t reason = HoldPage;
    int n = 0, replace = -1;
    bool hidden = false;
    WifiSec sec = WifiSec::Open;
    std::string ssid, psk;
};

struct WifiOptions {
    std::string run = "/run/funeos-wifi";
    std::string conf = "/data/funeos/wifi/wpa_supplicant.conf";
    std::string tool = "/usr/libexec/funeos-wifi/funeos-wifi";
    std::string shell = "/bin/sh";
    std::string iface = "wlan0";
    std::string daemon = "wpa_supplicant";
    std::string txt;
    int request_ms = 2000, ping_ms = 5000, ping_dark_ms = 60000, pong_ms = 2000, join_ms = 30000, address_ms = 15000, retry_ms = 2000;
    int helper_ms = board::kWifiHelperMs, lease_ms = 500;
    bool blocked = false;
    std::function<void(const std::string&)> log;
    std::function<void(const std::string&, uint32_t)> link;
    std::function<void(const WifiModel&)> news;
};

class WifiSend {
public:
    virtual ~WifiSend() {}
    virtual void post(const WifiCommand& c) = 0;
};

class Wifi : public WifiSend {
public:
    explicit Wifi(const WifiOptions& o) : o_(o) {}
    ~Wifi() { stop(); }
    bool start();
    void stop();
    bool up() const { return th_.joinable(); }
    void set_helper_ms(int ms) { o_.helper_ms = ms; }
    bool down() const { return down_.load(); }
    int event_fd() const { return efd_; }
    void post(const WifiCommand& c) override;
    bool take(WifiModel& m);
    void card(bool in);
    bool card_idle() const { return !reading_.load(); }
    pid_t tid() const { return tid_.load(); }

private:
    struct Sock {
        int fd = -1;
        std::string path;
    };
    struct Pending {
        bool on = false, saved = false;
        int id = -1, replace = -1, scans = 0;
        int64_t end = 0;
    };
    void loop();
    void command(const WifiCommand& c);
    void line(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
    bool open_sock(Sock& s);
    void close_sock(Sock& s);
    bool request(const std::string& cmd, std::string& reply);
    void read_events();
    void read_helper();
    void handle(const WpaEvent& e);
    void helper(const char* verb);
    void pump_helper(int64_t now);
    void helper_done(const std::string& out);
    bool attach();
    void fail_once();
    void resync();
    bool walk();
    bool status();
    void signal();
    bool networks();
    void scan();
    void join(const WifiCommand& c);
    void join_end(bool good, WifiJoin why);
    std::string net_text(int id) const;
    void connected(int id);
    void lease();
    void timers(int64_t now);
    void reconcile();
    void persist();
    void import_txt();
    bool import_live(const std::vector<WifiTxtNet>& nets);
    bool import_conf(const std::vector<WifiTxtNet>& nets);
    void mend_conf();
    void count_conf();
    bool daemon_alive() const;
    bool alive(pid_t p, const char* name) const;
    pid_t pid_file(const char* name) const;
    void order();
    void publish();
    int next_wait(int64_t now) const;
    int ping_wait() const { return lit_ ? o_.ping_ms : o_.ping_dark_ms; }

    WifiOptions o_;
    std::thread th_;
    std::mutex mu_;
    std::deque<WifiCommand> cmds_;
    WifiModel shown_, m_;
    bool fresh_ = false, quit_ = false, first_ = true;
    std::atomic<bool> stopping_{false}, card_{false}, reading_{false}, down_{false};
    std::atomic<pid_t> tid_{0};
    bool txt_ = false;
    int efd_ = -1, wake_ = -1;
    Sock cmd_, ev_;
    int seq_ = 0;
    uint8_t holds_ = 0;
    bool blocked_ = false, lit_ = true;
    std::string link_ip_;
    uint32_t link_gen_ = 0;
    bool want_ = false, raised_ = false, attached_ = false, scan_wanted_ = false, dead_ = false;
    bool down_again_ = false;
    std::vector<std::string> helpers_;
    pid_t hpid_ = -1;
    int hfd_ = -1;
    std::string hverb_, hout_;
    int64_t hend_ = 0;
    std::deque<std::string> events_;
    std::vector<WpaBss> bss_;
    Pending join_;
    int64_t ping_at_ = 0, pong_by_ = 0, retry_at_ = 0, assoc_at_ = 0, lease_at_ = 0, signal_at_ = 0;
    int signal_said_ = 0;
    int ping_fails_ = 0, retries_ = 0;
};

int64_t wifi_now_ms();

}
