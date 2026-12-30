#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>

#include "../net/net.h"

namespace fd {

class App;

constexpr int64_t kFindLinkMs = 20000;
constexpr int64_t kFindAskMs = 60000, kFindKeepMs = 60000;
constexpr int kFindRequestMs = 15000;

struct HandFacts {
    bool up = false, radio_ok = false, storage = false, screen_on = true, still = false, ring = true;
};

HandFacts hand_facts(const App& app, const NetService* net, int64_t now, bool ring);

struct HandOptions {
    NetService* net = nullptr;
    std::function<void(bool)> hold;
    std::function<void(uint32_t)> raise;
    std::function<long()> room;
};

class HandNet {
public:
    enum class Go : uint8_t { Wait, Ready, NoLink, Late, NoRoom };
    HandNet(const char* name, const HandOptions& o);
    ~HandNet();
    HandNet(const HandNet&) = delete;
    HandNet& operator=(const HandNet&) = delete;

    void set_quiet(bool q) { quiet_ = q; }
    bool quiet() const { return quiet_; }
    void begin();
    void drop();
    void keep(bool on);
    bool held() const { return held_; }
    bool take(int64_t now, NetDone& d, std::shared_ptr<NetSink>& sink);
    void seen(int64_t now, const HandFacts& f);
    void rest(int64_t now, const HandFacts& f);
    bool off(const HandFacts& f) const;
    Go ready(int64_t now, const HandFacts& f, bool busy = false);
    Go send(int64_t now, HttpRequest&& r, std::shared_ptr<NetSink> sink, uint64_t bytes);
    Go load(int64_t now, HttpRequest&& r, std::shared_ptr<NetSink> sink, uint64_t bytes);
    bool asked() const { return req_ != 0; }
    int event_fd() const { return box_->fd; }
    void drain();

private:
    struct Inbox {
        std::mutex mu;
        std::deque<NetDone> done;
        int fd = -1;
        ~Inbox();
    };
    void hold(bool on);

    const char* name_;
    HandOptions o_;
    std::shared_ptr<Inbox> box_;
    std::shared_ptr<NetSink> sink_;
    uint64_t req_ = 0;
    int64_t from_ = -1, up_at_ = -1, ring_from_ = -1, kept_ = -1;
    bool held_ = false, quiet_ = false, reasked_ = false;
};

}
