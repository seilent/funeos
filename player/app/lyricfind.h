#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "../lib/art.h"
#include "../lib/lyricfind.h"
#include "fetchlyrics.h"
#include "handnet.h"

namespace fd {

constexpr uint32_t kFindJob = 0x80000000u;

struct FindFacts : HandFacts {
    bool on = false;
    int64_t wall = 0;
    std::string card;
    std::shared_ptr<const Snapshot> snap;
};

FindFacts find_facts(const App& app, const NetService* net, int64_t now, bool ring);

struct FindOptions : HandOptions {
    std::string version;
    ArtService* art = nullptr;
};

class LyricFind {
public:
    explicit LyricFind(const FindOptions& o) : o_(o), net_("lyric search", o) {}
    LyricFind(const LyricFind&) = delete;
    LyricFind& operator=(const LyricFind&) = delete;

    void search(uint32_t track, const std::string& title, const std::string& artist);
    void pick(size_t row);
    void stop();
    void set_quiet(bool q) { net_.set_quiet(q); }
    void tick(int64_t now, const FindFacts& f);
    void lrc_done(const LrcDone& d);
    int64_t due(int64_t now) const;
    bool kicked() const { return kick_; }
    int event_fd() const { return net_.event_fd(); }
    void drain() { net_.drain(); }
    const FindView& view() const { return view_; }

private:
    enum class Step : uint8_t { Idle, Lrclib, Netease, Text };
    struct Body : NetSink {
        void put(const uint8_t* p, size_t n) override { text.append((const char*)p, n); }
        std::string text;
    };

    void begin(Step s, FindState st);
    void end(FindState st);
    void drop();
    void send(int64_t now);
    void next(bool answered);
    void lose(FindState st);
    void got(const NetDone& d, Body& b);
    void take_hits();
    void put(const FindHit& h);
    LrcJob job(LrcJob::Kind k);

    FindOptions o_;
    HandNet net_;
    FindView view_;
    FindFacts f_;
    Step step_ = Step::Idle;
    std::string title_, artist_;
    std::vector<FindHit> hits_;
    std::shared_ptr<FindReader> reader_;
    std::shared_ptr<const Snapshot> snap_;
    uint32_t track_ = kNone, job_ = 0, seq_ = 0;
    size_t at_ = 0;
    bool kick_ = false, answered_ = false;
};

}
