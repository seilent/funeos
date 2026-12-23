#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include "../link/svclink.h"
#include "../net/scrob.h"
#include "../ui/scrobview.h"

namespace fd {

class App;
class ScrobSend;

constexpr int64_t kScrobSignFastMs = 5000;
constexpr int64_t kScrobSignSlowMs = 15000;
constexpr int64_t kScrobSignFastForMs = 300000;
constexpr int64_t kScrobSignTokenMs = 3600000;
constexpr int64_t kScrobSignMarginMs = 60000;
constexpr int64_t kScrobSignRetryMs = 5000;
constexpr int kScrobSignTokenRetries = 3;
constexpr int kScrobSignUnknown = 3;
constexpr int64_t kScrobSignLinkMs = 45000;
constexpr int64_t kScrobSignRequestMs = 30000;
constexpr int64_t kScrobSignDeadlineMs = 15000;
constexpr int64_t kScrobSignBackMs = 60000;
constexpr int64_t kScrobSignBackMaxMs = 3600000;
constexpr uint64_t kScrobSignCap = 16 * 1024;

enum class ScrobSignState : uint8_t { None, Starting, Pending, Done, Failed };
enum class ScrobSignWhy : uint8_t { None, Code, Expired, NoNetwork, Stopped, Unknown, Store, Cancelled };
enum class ScrobLbState : uint8_t { None, Checking, Ok, Invalid, NoNetwork, Failed, Store };
enum class ScrobLbStart : uint8_t { Started, Busy, Bad };

struct ScrobSignFacts {
    bool up = false, radio_ok = false, storage = false, screen_on = true, sleep = false;
    bool operator==(const ScrobSignFacts& o) const
    {
        return up == o.up && radio_ok == o.radio_ok && storage == o.storage && screen_on == o.screen_on &&
               sleep == o.sleep;
    }
    bool operator!=(const ScrobSignFacts& o) const { return !(*this == o); }
};

ScrobSignFacts scrob_sign_facts(const App& app, const NetService* net);

class ScrobSignIn;
ScrobView scrob_ui_view(const ScrobSend& send, const ScrobSignIn& sign, bool online);

struct ScrobSignOptions {
    std::string lastfm = kScrobLastFmUrl, lb = kScrobListenBrainzUrl, version;
    NetService* net = nullptr;
    ScrobSend* send = nullptr;
    std::function<void(bool)> hold;
};

class ScrobSignIn {
public:
    explicit ScrobSignIn(const ScrobSignOptions& o);
    ~ScrobSignIn();
    ScrobSignIn(const ScrobSignIn&) = delete;
    ScrobSignIn& operator=(const ScrobSignIn&) = delete;

    bool pair() const { return has_pair_; }
    bool start(bool web);
    void cancel();
    void set_quiet(bool q) { quiet_ = q; }
    void tick(int64_t now, const ScrobSignFacts& f);
    int64_t due(int64_t now) const;
    bool kicked() const { return kick_; }
    int event_fd() const { return box_ ? box_->fd : -1; }
    void drain();

    bool active() const { return state_ == ScrobSignState::Starting || state_ == ScrobSignState::Pending; }
    ScrobSignState state() const { return state_; }
    ScrobSignWhy why() const { return why_; }
    int code() const { return code_; }
    bool web() const { return web_; }
    bool paused() const { return paused_; }
    uint32_t gen() const { return gen_; }
    uint32_t token_gen() const { return tok_gen_; }
    uint32_t seq() const { return seq_; }
    int64_t expires_at() const { return state_ == ScrobSignState::Pending ? expires_at_ : 0; }
    std::string url() const;
    bool link(std::string& key, std::string& token) const;

    ScrobLbStart lb_check(std::string& token);
    ScrobLbState lb_state() const { return lb_state_; }
    bool lb_take(ScrobLbState& st, std::string& user);

private:
    enum class Kind : uint8_t { None, Token, Session, Lb };
    struct Inbox {
        std::mutex mu;
        std::deque<std::pair<NetDone, std::shared_ptr<ScrobAuthSink>>> done;
        int fd = -1;
        ~Inbox();
    };
    struct Req {
        uint64_t id = 0;
        Kind kind = Kind::None;
        uint32_t gen = 0, tok = 0;
        int64_t deadline = -1;
        bool cancelled = false;
    };

    uint64_t submit(HttpRequest r);
    void send(int64_t now, Kind k);
    void send_lb(int64_t now);
    void lb_tick(int64_t now, const ScrobSignFacts& f);
    void lb_end(ScrobLbState st);
    void got_lb(const NetDone& d, ScrobAuthSink& s);
    void got(int64_t now, const NetDone& d, ScrobAuthSink& s);
    void got_token(int64_t now, const ScrobAuthOut& o, ScrobAuthSink& s);
    void got_session(int64_t now, const ScrobAuthOut& o, ScrobAuthSink& s);
    void renew(int64_t now);
    void end(ScrobSignState st, ScrobSignWhy why, int code, const char* note);
    void drop_req();
    void set_hold(bool on);
    void back(int64_t now, int64_t wait_s);
    int64_t gap(int64_t now) const;
    void changed() { seq_++; }

    ScrobSignOptions o_;
    std::shared_ptr<Inbox> box_;
    ScrobSignState state_ = ScrobSignState::None;
    ScrobSignWhy why_ = ScrobSignWhy::None;
    ScrobLbState lb_state_ = ScrobLbState::None;
    Req req_, lb_req_;
    std::string token_, key_, lb_token_, lb_user_;
    int code_ = 0, tries_ = 0, unknown_ = 0;
    uint32_t gen_ = 0, tok_gen_ = 0, seq_ = 0;
    int64_t next_at_ = 0, got_at_ = -1, expires_at_ = 0, down_at_ = -1, back_ms_ = 0;
    bool has_pair_ = false, web_ = false, renewed_ = false, paused_ = false, held_ = false, kick_ = false;
    bool up_ = false, quiet_ = false;
};

class ScrobWeb : public LinkScrobSign {
public:
    ScrobWeb(ScrobSend& send, ScrobSignIn& sign) : send_(send), sign_(sign) {}
    void note(const ScrobView& v);
    uint32_t web_seq() const override { return seq_; }
    LinkScrobState web_state() const override;
    bool web_link(std::string& key, std::string& token) const override { return sign_.link(key, token); }
    uint8_t web_lastfm(bool start) override;
    int web_lb(std::string& token) override;
    int web_lb_result(std::string& user) override;
    uint8_t web_out(int service) override;

private:
    ScrobSend& send_;
    ScrobSignIn& sign_;
    ScrobView view_;
    bool noted_ = false;
    uint32_t seq_ = 1;
};

}
