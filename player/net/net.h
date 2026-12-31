#pragma once
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <thread>
#include <vector>

#include "clock.h"
#include "http.h"
#include "url.h"

namespace fd {

class WifiSend;
class TlsContext;

enum class NetClass : uint8_t { Stream, Api, Art, Download };
enum class NetResult : uint8_t { Ok, Cancelled, NoNetwork, Timeout, TlsError, BadReply, Failed };
const char* net_result_name(NetResult r);

constexpr int kPrioRefresh = 0, kPrioManifest = 1, kPrioCatalog = 2, kPrioReport = 3;
constexpr int kStreamCurrent = 0, kStreamNext = 1;
constexpr int kNetSlots = 4;
constexpr int kNetSeedWaitMs = 20;
constexpr int kNetRandWaitMs = 1000;
constexpr uint32_t kNetHoldSvc = 1;
constexpr uint32_t kNetHoldPage = 2;
constexpr uint32_t kNetHoldScrob = 4;
constexpr uint32_t kNetHoldWeb = 8;
constexpr uint32_t kNetHoldFetch = 16;
constexpr uint32_t kNetHoldSign = 32;
constexpr uint32_t kNetHoldFind = 64;
constexpr uint32_t kNetHoldTags = 128;
constexpr uint32_t kNetHoldSync = 256;
constexpr uint32_t kNetHoldUpdate = 512;
constexpr uint32_t kNetHoldRadio = 1024;

struct HttpRequest {
    std::string method = "GET", url;
    HttpHeaders headers;
    std::string body;
    std::function<size_t(uint8_t*, size_t)> body_read;
    int64_t body_size = -1, range_from = -1, range_to = -1;
    NetClass cls = NetClass::Api;
    int prio = kPrioCatalog;
    int connect_ms = 10000, first_byte_ms = 15000, idle_ms = 15000, queue_ms = 0, total_ms = 0, max_idle_ms = 0;
    uint64_t body_cap = 512 * 1024;
    int redirects = 5;
    bool anchor = false, bootstrap = false, same_host = false, log_hops = false, no_resend = false, plain = false;
    std::vector<std::string> hosts;
};

struct NetConnect {
    std::string host;
    int port = 443;
    bool tls = true;
    NetClass cls = NetClass::Api;
    int prio = kPrioCatalog;
    int connect_ms = 10000, idle_ms = 0;
};

class NetSink {
public:
    virtual ~NetSink() {}
    virtual void head(const HttpResponse&) {}
    virtual size_t room() { return SIZE_MAX; }
    virtual void put(const uint8_t* p, size_t n) = 0;
};

struct NetDone {
    uint64_t id = 0;
    NetResult result = NetResult::Ok;
    HttpResponse resp;
    uint64_t bytes = 0;
    std::string error, suite, version;
    bool resumed = false, reused = false, over_cap = false, wrote = false, resend_refused = false, peer_closed = false;
    bool dated = false;
};
using NetDoneFn = std::function<void(const NetDone&)>;

struct NetStats {
    int conns = 0, max_conns = 0, idle = 0, active = 0, queued = 0;
    uint32_t opened = 0, reused = 0, idle_closed = 0, peer_closed = 0, retried = 0, handshakes = 0, resumed = 0;
    uint32_t dns_queries = 0, dns_tcp = 0, dns_ignored = 0, dns_cached = 0;
    uint32_t sntp_ok = 0, sntp_bad = 0, started[kNetSlots] = {};
    std::string sntp_why;
};

struct NetOptions {
    std::string ca_der = "/usr/share/funeos/ca.der", ca_idx = "/usr/share/funeos/ca.idx";
    std::string resolv = "/etc/resolv.conf";
    std::string netoff;
    int dns_port = 53, dns_try_ms = 2000, dns_tries = 2;
    std::string sntp_host = "pool.ntp.org";
    int sntp_port = 123, sntp_ms = 3000;
    std::vector<int> sntp_retry_ms = {5000, 15000}, sntp_late_ms = {30000, 60000, 300000};
    int idle_keep_ms = 30000, cap = kNetSlots, nice = 0;
    NetClock* clock = nullptr;
    WifiSend* wifi = nullptr;
    std::function<void(const std::string&)> log;
    std::function<void(int64_t)> on_date;
    std::function<int64_t()> mono;
    std::function<void()> on_poll;
};

class NetService {
public:
    explicit NetService(const NetOptions& o);
    ~NetService();
    bool start(std::string& err);
    void stop();
    bool up() const { return th_.joinable(); }
    bool down() const { return down_.load(); }
    uint64_t submit(HttpRequest r, std::shared_ptr<NetSink> sink, NetDoneFn done);
    uint64_t connect(const NetConnect& c, std::shared_ptr<NetSink> sink, NetDoneFn done);
    void send(uint64_t id, std::string data);
    void cancel(uint64_t id);
    void resume(uint64_t id);
    void poke();
    void reprio(uint64_t id, int prio);
    void set_link(const std::string& ip, uint32_t gen);
    void hold(uint32_t who, bool on);
    bool hold_beside(uint32_t who);
    void set_page(bool on);
    void set_wifi(WifiSend* w);
    void pause_bulk(bool on);
    void reload();
    bool link_up() const { return link_.load(); }
    bool netoff() const { return netoff_.load(); }
    bool client_hold() const;
    uint32_t holds() const;
    bool page() const;
    int64_t sntp_wait_ms() const;
    bool time_waits(int64_t up_ms) const;
    NetStats stats() const;
    NetClock& clock() { return *clock_; }
    const NetClock& clock() const { return *clock_; }
    size_t roots() const;
    pid_t tid() const { return tid_.load(); }

    struct Conn;
    struct Req;
    struct Lookup;

private:
    struct Cmd {
        enum Type { Submit, Cancel, Resume, Send, Link, Pause, Netoff, Prio } type = Submit;
        uint64_t id = 0;
        std::unique_ptr<Req> req;
        std::string text;
        uint32_t gen = 0;
        int prio = 0;
        bool on = false;
    };
    void post(Cmd c);
    void post_hold();
    int64_t mono_ms() const;
    uint64_t new_id();
    void loop();
    void commands();
    void schedule();
    Req* pick(int slot);
    void begin(Req* r, int slot);
    void acquire(Req* r);
    Conn* make_conn(Req* r);
    void close_conn(Conn* c, bool idle_close = false);
    void resolve(const std::string& name, std::function<void(int, uint32_t, const std::string&)> cb);
    void lookup_send(Lookup* l);
    void lookup_tcp(Lookup* l);
    void lookup_read(Lookup* l);
    void lookup_end(Lookup* l, int rc, uint32_t addr, const std::string& why);
    void resolved(uint64_t cid, int rc, uint32_t addr, const std::string& why);
    void conn_event(Conn* c, uint32_t ev);
    void conn_ready(Conn* c);
    void conn_fail(Conn* c, NetResult res, const std::string& why);
    void handshake(Conn* c);
    void drive(Req* r);
    bool send_some(Req* r);
    void recv_some(Req* r);
    bool on_head(Req* r);
    void restart(Req* r);
    void finish(Req* r, NetResult res, const std::string& why = "");
    void fail_all(NetResult res, const std::string& why);
    void seed(int64_t now);
    bool tls_waits() const;
    void random_watch();
    void random_read();
    void arm(int fd, uint64_t tag, uint32_t ev, uint32_t& have);
    void timers(int64_t now);
    int64_t next_deadline() const;
    void sntp_start();
    void sntp_reset();
    void sntp_send();
    void sntp_read();
    void sntp_end(bool ok, const std::string& why);
    void line(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
    void stat_conns();

    NetOptions o_;
    std::unique_ptr<NetClock> own_clock_;
    NetClock* clock_;
    std::unique_ptr<TlsContext> tls_;
    bool tls_up_ = false;
    int64_t seed_at_ = -1, random_from_ = -1;
    std::atomic<bool> down_{false};
    std::thread th_;
    mutable std::mutex mu_, smu_;
    std::deque<Cmd> cmds_;
    bool quit_ = false;
    std::atomic<bool> link_{false}, netoff_{false};
    std::atomic<pid_t> tid_{0};
    uint64_t next_id_ = 1;
    uint32_t holds_ = 0;
    bool held_ = false, page_ = false;
    int ep_ = -1, wake_ = -1, random_fd_ = -1;
    NetStats st_;

    std::map<uint64_t, std::unique_ptr<Req>> reqs_;
    std::vector<Req*> queue_;
    Req* slots_[kNetSlots] = {};
    std::map<uint64_t, std::unique_ptr<Conn>> conns_;
    std::map<uint64_t, std::unique_ptr<Lookup>> lookups_;
    struct Cached {
        std::vector<uint32_t> addrs;
        int64_t until = 0;
    };
    std::map<std::string, Cached> cache_;
    std::vector<uint32_t> servers_;
    std::string ip_;
    uint32_t gen_ = 0;
    bool paused_ = false, off_ = false;
    uint64_t seq_ = 0, obj_ = 1;
    int sntp_fd_ = -1;
    uint32_t sntp_ev_ = 0;
    uint64_t sntp_x_ = 0;
    int64_t sntp_until_ = -1, sntp_retry_at_ = -1, sntp_miss_at_ = -1;
    size_t sntp_retries_ = 0, sntp_late_ = 0;
    bool sntp_done_ = false, sntp_got_ = false, sntp_held_ = false;
};

int64_t net_now_ms();

}
