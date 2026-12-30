#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../lib/feedlist.h"
#include "handnet.h"

namespace fd {

class ArtService;
class Sys;
class UpdSink;
struct UpdDone;

constexpr int64_t kUpdGiveUpMs = 300000;
constexpr int64_t kUpdKeepMs = 60000;
constexpr int64_t kUpdLitMs = 250, kUpdDarkMs = 1000;
constexpr int64_t kUpdDayS = 86400, kUpdDayWaitMs = 60000, kUpdDayAgainMs = 3600000;

enum class UpdPhase : uint8_t { Idle, Looking, Newer, Downloading, Waiting, Checking, Done, Failed };
enum class UpdWhy : uint8_t {
    None,
    UpToDate,
    Stopped,
    Closed,
    NoWifi,
    NoNetwork,
    Server,
    List,
    Signature,
    Older,
    Battery,
    NoSpace,
    NoCard,
    Storage,
    Taken,
    Held,
    Other,
    Memory,
    Write,
    Mismatch,
};

struct UpdView {
    UpdPhase phase = UpdPhase::Idle;
    UpdWhy why = UpdWhy::None;
    std::string version;
    std::vector<std::string> notes;
    uint64_t size = 0, done = 0, need = 0;
    int percent = 0, waited_s = 0, retry_s = 0, still_s = 0;
};

struct UpdFacts {
    HandFacts hand;
    bool battery = true, card = true, format = false, awake = true;
};

UpdFacts upd_facts(const App& app, const NetService* net, const Sys* sys, int64_t now, bool ring);

struct UpdFetchOptions : HandOptions {
    ArtService* art = nullptr;
    bool open = false;
    std::function<uint32_t()> left;
    std::function<void(const UpdDone&)> ready;
    int64_t looked_s = 0;
    std::function<void(int64_t utc_s)> looked;
};

class UpdFetch {
public:
    explicit UpdFetch(const UpdFetchOptions& o);
    ~UpdFetch();
    UpdFetch(const UpdFetch&) = delete;
    UpdFetch& operator=(const UpdFetch&) = delete;

    bool look(int64_t now);
    void look_day(int64_t now);
#if FD_DEVCTL
    bool look_above(int64_t now, uint32_t above);
    bool day_dev()
    {
        day_dev_ = open_;
        return open_;
    }
    std::string note() const;
#endif
    bool start(int64_t now);
    bool stop(int64_t now);
    void quit();
    void tick(int64_t now, const UpdFacts& f);
    int64_t due(int64_t now) const;
    bool kicked() const { return kick_; }
    bool busy() const { return step_ != Step::None; }
    bool holding() const { return net_.held(); }
    int event_fd() const { return net_.event_fd(); }
    void drain() { net_.drain(); }
    const UpdView& view() const { return view_; }

private:
    enum class Step : uint8_t { None, List, Sig, Verify, Begin, Ask, Load, Pause, End };

    bool look_from(int64_t now, uint32_t above, bool low);
    void newer(int64_t now);
    void day_drop(bool back);
    void day_done(UpdPhase p, UpdWhy w, int64_t now);
    void to(Step s, UpdPhase p, UpdWhy w, int64_t now);
    void end(UpdPhase p, UpdWhy w, int64_t now);
    void pause(UpdWhy w, int64_t now);
    void refused(const UpdDone& d, const UpdFacts& f, int64_t now);
    void stored(const UpdDone& d, const UpdFacts& f, int64_t now);
    void got(const NetDone& d, NetSink& sink, int64_t now);
    void got_list(const std::string& text, int64_t now);
    void got_sig(const std::string& text, int64_t now);
    void got_part(const NetDone& d, int64_t now);
    void guard(const UpdFacts& f, int64_t now);
    void step(const UpdFacts& f, int64_t now);
    void step_text(const UpdFacts& f, int64_t now);
    void step_begin(int64_t now);
    void step_ask(const UpdFacts& f, int64_t now);
    void step_load(int64_t now);
    void check(int64_t now);
    void drop_sink();

    ArtService* art_;
    NetService* service_;
    bool open_;
    std::function<uint32_t()> left_;
    std::function<void(const UpdDone&)> ready_;
    std::function<void(int64_t)> looked_;
    HandNet net_;
    std::shared_ptr<UpdSink> sink_;
    UpdView view_;
    Step step_ = Step::None;
    UpdWhy last_ = UpdWhy::NoNetwork;
    FeedRow row_, old_row_;
    std::string sig_, old_sig_;
    uint32_t above_ = 0, ids_ = 0, ask_ = 0, off_ = 0, best_ = 0, seen_ = 0;
    size_t tries_ = 0;
    int64_t from_ = 0, moved_at_ = 0, begun_ = 0, next_at_ = 0, day_s_ = 0, day_at_ = -1;
#if FD_DEVCTL
    bool day_dev_ = false;
#endif
    bool low_ = false, old_low_ = false, kick_ = false, lit_ = true, day_ = false;
};

}
