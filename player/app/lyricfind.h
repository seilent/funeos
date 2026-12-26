#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../lib/art.h"
#include "../lib/lyricfind.h"
#include "../net/net.h"
#include "fetchlyrics.h"

namespace fd {

constexpr int64_t kFindLinkMs = 20000;
constexpr int64_t kFindAskMs = 60000, kFindKeepMs = 60000;
constexpr int kFindRequestMs = 15000;
constexpr uint32_t kFindJob = 0x80000000u;

struct FindFacts {
    bool up = false, radio_ok = false, storage = false, screen_on = true, still = false, on = false, ring = true;
    int64_t wall = 0;
    std::string card;
    std::shared_ptr<const Snapshot> snap;
};

FindFacts find_facts(const App& app, const NetService* net, int64_t now, bool ring);

struct FindOptions {
    std::string version;
    NetService* net = nullptr;
    ArtService* art = nullptr;
    std::function<void(bool)> hold;
    std::function<void(uint32_t)> raise;
    std::function<long()> room;
};

class LyricFind {
public:
    explicit LyricFind(const FindOptions& o);
    ~LyricFind();
    LyricFind(const LyricFind&) = delete;
    LyricFind& operator=(const LyricFind&) = delete;

    void search(uint32_t track, const std::string& title, const std::string& artist);
    void pick(size_t row);
    void stop();
    void set_quiet(bool q) { quiet_ = q; }
    void tick(int64_t now, const FindFacts& f);
    void lrc_done(const LrcDone& d);
    int64_t due(int64_t now) const;
    bool kicked() const { return kick_; }
    int event_fd() const { return box_ ? box_->fd : -1; }
    void drain();
    const FindView& view() const { return view_; }

private:
    enum class Step : uint8_t { Idle, Lrclib, Netease, Text };
    struct Inbox {
        std::mutex mu;
        std::deque<NetDone> done;
        int fd = -1;
        ~Inbox();
    };
    struct Body : NetSink {
        void put(const uint8_t* p, size_t n) override { text.append((const char*)p, n); }
        std::string text;
    };

    void begin(Step s, FindState st);
    void end(FindState st);
    void set_hold(bool on);
    void drop();
    void send(int64_t now);
    void next(bool answered);
    void lose(FindState st);
    void got(int64_t now, const NetDone& d);
    void take_hits();
    void put(const FindHit& h);
    LrcJob job(LrcJob::Kind k);

    FindOptions o_;
    std::shared_ptr<Inbox> box_;
    FindView view_;
    FindFacts f_;
    Step step_ = Step::Idle;
    std::string title_, artist_;
    std::vector<FindHit> hits_;
    std::shared_ptr<FindReader> reader_;
    std::shared_ptr<Body> sink_;
    std::shared_ptr<const Snapshot> snap_;
    uint64_t req_ = 0;
    uint32_t track_ = kNone, job_ = 0, seq_ = 0;
    size_t at_ = 0;
    int64_t from_ = -1, up_at_ = -1, ring_from_ = -1, kept_ = -1;
    bool held_ = false, kick_ = false, quiet_ = false, answered_ = false, reasked_ = false;
};

}
