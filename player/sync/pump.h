#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../link/frame.h"
#include "beacon.h"
#include "clocks.h"
#include "keys.h"
#include "noise.h"
#include "pairing.h"
#include "view.h"

namespace fd {

constexpr int kSyncPort = 27734;
constexpr const char* kSyncHello = "FSY1";
constexpr size_t kSyncHelloHead = 7;
constexpr size_t kSyncGuests = 6, kSyncGuestsPerIp = 2, kSyncNearMax = 16;
constexpr size_t kSyncQueueMax = 262144, kSyncSealAhead = 32768;
constexpr int kSyncSockBuf = 131072, kSyncPackets = 64, kSyncReads = 4;
constexpr int64_t kSyncBindMs = 2000, kSyncBindStepMs = 100;
constexpr int64_t kSyncDialMs = 5000, kSyncProveMs = 15000, kSyncGoneMs = 15000, kSyncAliveMs = 5000;
constexpr int64_t kSyncByeMs = 1000, kSyncWaitMs = 3000, kSyncRestMs = 30000, kSyncFloodMs = 200;
constexpr int64_t kSyncBeaconFastMs = 2000, kSyncBeaconSlowMs = 10000, kSyncFastForMs = 20000, kSyncNearMs = 35000;
constexpr int64_t kSyncDigitsMs = 90000, kSyncCoolMs = 60000, kSyncCoolMaxMs = 3600000;
constexpr int64_t kSyncShowMs = 8000, kSyncEarlyMs = 600000;
constexpr size_t kSyncEarlyMax = 3;
constexpr int64_t kSyncWorkMs = 1000;
constexpr int64_t kSyncExpireMs = 60000, kSyncByeRestMs = 10000;

enum class SyncHi : uint8_t { Session = 1, Pair, Show, Box, No };
enum class SyncSaid : uint8_t { Ok, Stranger, Busy, Newer, Again };
enum class SyncBye : uint8_t { End = 1, Twice, Left };
enum class SyncPlain : uint8_t { Alive, Frame, Bye };

struct SyncSockets {
    int tcp = -1, udp = -1, error = 0;
    uint32_t mask = 0;
};

struct SyncPumpOptions {
    std::string dir;
    int port = kSyncPort;
    std::vector<std::string> beacon_to = {"255.255.255.255"};
    std::function<SyncTime()> time;
    std::function<void()> wake;
    std::function<void(int64_t)> work;
    std::function<SyncSockets(const SyncServe&, int)> open;
};

enum class SyncNote : uint8_t { Keys, Net, Near, Up, Frame, Down, Stranger, Newer, Digits, Paired, PairEnd };

struct SyncEvent {
    SyncNote what = SyncNote::Net;
    uint64_t link = 0;
    WebKey key{};
    std::string ip, text;
    SyncBye bye = SyncBye::End;
    bool told = false;
    LinkFrame frame;
    uint32_t digits = 0;
    SyncPairEnd end = SyncPairEnd::None;
    SyncBox box;
    SyncGroupId group{};
};

struct SyncPumpState {
    bool ready = false, serving = false;
    std::string keys, net;
    WebKey key{};
    std::vector<SyncPeer> peers;
    std::vector<SyncNear> near;
};

SyncSockets sync_open(const SyncServe& s, int port);
bool sync_near_ip(const std::string& ip, const std::string& own, uint32_t mask);

class SyncPump {
public:
    explicit SyncPump(SyncPumpOptions o);
    ~SyncPump();
    SyncPump(const SyncPump&) = delete;
    SyncPump& operator=(const SyncPump&) = delete;

    bool start(std::string& err);
    void stop();
    void serve(const SyncServe& s);
    void put(const SyncPeer& p);
    void drop(const WebKey& key);
    [[nodiscard]] bool send(uint64_t link, const std::vector<uint8_t>& frame);
    void close(uint64_t link, SyncBye why);
    void pair(const std::string& ip);
    void pair_answer(bool ok, uint64_t id, uint32_t digits, const SyncBox& mine, bool busy = false);
    size_t queued(uint64_t link) const;
    void take(std::vector<SyncEvent>& out);
    void nudge() { poke(); }
    void remake();
    SyncPumpState state() const;

private:
    enum class St : uint8_t { Dial, Hello, Answer, Pair, Up, Closing };

    struct Conn {
        uint64_t id = 0;
        int fd = -1;
        St st = St::Hello;
        bool out = false, proven = false, again = false, dead = false, pair = false;
        std::string ip, in, tx, group;
        uint16_t port = 0;
        size_t sent = 0;
        WebKey key{};
        int64_t born = 0, rx_at = 0, tx_at = 0, end_at = 0;
        uint32_t ev = 0;
        std::unique_ptr<SyncHandshake> hs;
        SyncCipher seal, open;
        std::unique_ptr<SyncReader> reader;
        std::deque<std::string> plain;
    };

    struct Cmd {
        enum Type { Serve, Put, Drop, Send, Close, Pair, Answer, Remake } type = Serve;
        SyncServe serve;
        SyncPeer peer;
        uint64_t link = 0;
        SyncBye why = SyncBye::End;
        std::string data;
        bool ok = false, busy = false;
        uint32_t digits = 0;
        SyncBox box;
    };

    struct Rest {
        WebKey key{};
        std::string ip;
        int64_t until = 0;
    };

    void post(Cmd c);
    void poke();
    void tell(SyncEvent e);
    void show();
    void loop();
    void commands(int64_t now);
    void serve_now(const SyncServe& s, int64_t now);
    void open_now(int64_t now);
    void close_all(SyncBye why, int64_t now);
    void close_sockets();
    void load();
    void members();
    void accept_all(int64_t now);
    void packets(int64_t now);
    void beacon(int64_t now);
    void look(int64_t now);
    bool dial(const SyncPeer& p, const std::string& ip, uint16_t port, bool again, int64_t now);
    Conn* call(const std::string& ip, uint16_t port, int64_t now);
    bool hello(Conn& c);
    void on_conn(Conn& c, uint32_t ev, int64_t now);
    bool fill(Conn& c, size_t want, int64_t now);
    void greet(Conn& c, int64_t now);
    void answered(Conn& c, int64_t now);
    void say(Conn& c, SyncSaid code, const std::string& msg);
    void up(Conn& c, int64_t now);
    void proven(Conn& c, int64_t now);
    void records(Conn& c, int64_t now);
    void plain(Conn& c, std::string& p, int64_t now);
    void flush(Conn& c, int64_t now);
    void bye(Conn& c, SyncBye why, int64_t now);
    void drop(Conn& c, const std::string& why, bool told = false, SyncBye bye = SyncBye::End);
    SyncPairMe me() const;
    void pair_now(const std::string& ip, int64_t now);
    void pair_said(const Cmd& a, int64_t now);
    bool pair_box(int64_t now);
    void pair_begin(Conn& c, bool in);
    void pair_read(Conn& c, int64_t now);
    void pair_show(Conn& c, int64_t now);
    void pair_settle(Conn& c, int64_t now);
    void pair_over(SyncPairEnd why, bool say, int64_t now);
    SyncPairEnd box_good(const SyncBox& b) const;
    void rest(const WebKey& key, const std::string& ip, int64_t until);
    bool resting(const WebKey& key, const std::string& ip, int64_t now) const;
    void arm(int fd, uint64_t tag, uint32_t ev, uint32_t& have);
    void arm(Conn& c);
    void timers(int64_t now);
    int wait_ms(int64_t pass, int64_t now) const;
    Conn* find(uint64_t id);
    bool full() const;

    SyncPumpOptions o_;
    SyncKeys keys_;
    SyncBeacons beacons_{keys_};
    SyncTries in_, out_;
    std::thread th_;
    int ep_ = -1, wake_ = -1;

    mutable std::mutex mu_;
    std::deque<Cmd> cmds_;
    std::vector<SyncEvent> events_;
    std::map<uint64_t, size_t> queued_;
    SyncPumpState state_;
    size_t waiting_ = 0;
    bool quit_ = false;

    SyncServe serve_;
    SyncSockets socks_;
    uint32_t tcp_ev_ = 0, udp_ev_ = 0, wake_ev_ = 0;
    std::string net_;
    std::vector<std::unique_ptr<Conn>> conns_;
    std::vector<SyncNear> near_;
    std::vector<Rest> rests_;
    std::unique_ptr<SyncPairing> pair_;
    uint64_t pair_conn_ = 0;
    std::string pair_ip_, pair_box_;
    bool pair_in_ = false, pair_shown_ = false;
    std::vector<int64_t> pair_early_;
    int64_t pair_shut_ = 0;
    std::vector<WebKey> member_keys_;
    SyncTime their_time_;
    WebCool cool_{0, kSyncCoolMs, kSyncCoolMaxMs};
    uint64_t next_ = 16;
    int64_t since_ = 0, beacon_at_ = 0, bind_from_ = -1, bind_at_ = -1, expire_at_ = 0, tcp_at_ = -1, udp_at_ = -1;
    int accept_err_ = 0, epoll_err_ = 0;
    bool loaded_ = false, bad_net_ = false, owed_ = false;
};

}
