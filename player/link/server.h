#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "session.h"

namespace fd {

class App;
class Snapshot;

struct LinkSig {
    uint64_t track = 0;
    std::string title;
    int source = 0, output = 0, repeat = 0, volume = 0, max_volume = 0;
    bool playing = false, shuffle = false;
    uint32_t queue_rev = 0, slot = 0, slots = 0;
    int64_t position = 0;

    bool same(const LinkSig& o) const
    {
        return track == o.track && title == o.title && source == o.source && output == o.output &&
               repeat == o.repeat && volume == o.volume && max_volume == o.max_volume && playing == o.playing &&
               shuffle == o.shuffle && queue_rev == o.queue_rev && slot == o.slot && slots == o.slots;
    }
};

class LinkServer : public LinkHandler {
public:
    LinkServer(App& app, const LinkHello& hello) : app_(app), hello_(hello) {}
    ~LinkServer();
    LinkServer(const LinkServer&) = delete;
    LinkServer& operator=(const LinkServer&) = delete;

    void set_epoll(int ep) { ep_ = ep; }
    void open(int fd, const std::string& device, bool refused, int64_t now);
    void end(const std::string& device, const std::string& why);
    void bye(uint8_t reason, int64_t now);
    bool owns(int fd) const;
    void poll(int64_t now);
    int64_t next_at() const { return next_at_; }
    bool connected() const;
    size_t sessions() const { return peers_.size(); }
    void command(LinkCommand& c, int64_t now) override;

private:
    struct Peer {
        std::unique_ptr<LinkSession> s;
        std::string device;
        uint32_t gen = 0;
        bool refused = false, hello = false;
        int fd = -1, events = 0;
    };

    void tick(Peer& p, int64_t now);
    void watch(Peer& p);
    void unwatch(int fd);
    void state(Peer& p, int64_t now);
    uint32_t lib_rev();

    App& app_;
    LinkHello hello_;
    std::vector<std::unique_ptr<Peer>> peers_;
    Peer* ticking_ = nullptr;
    int ep_ = -1;
    uint32_t gen_ = 0, lib_rev_ = 0;
    const Snapshot* lib_ = nullptr;
    std::vector<int> gone_;
    LinkSig sent_;
    int64_t sent_at_ = -1, next_at_ = -1, seen_ = -1;
};

}
