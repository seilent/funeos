#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "frame.h"
#include "svclink.h"

namespace fd {

constexpr size_t kLinkQueueBytes = 65536;
constexpr size_t kLinkReadBytes = 65536;
constexpr int64_t kLinkWriteHoldMs = 1000;

struct LinkEqSlot {
    std::string key, label;
};

struct LinkAboutLine {
    std::string title, value;
    bool mixed = false;
    bool operator==(const LinkAboutLine& o) const { return title == o.title && value == o.value && mixed == o.mixed; }
};

LinkWriter link_about_rec(const LinkAboutLine& a);
std::vector<uint8_t> link_error_body(uint8_t code, const std::string& text);

struct LinkPkgWent {
    std::string version;
    uint32_t seq = 0;
    uint8_t why = 0;
};

struct LinkHello {
    std::string board, version, image_build, image_version, image_left, pkg_armed, pkg_prompt;
    LinkPkgWent pkg_went;
    uint32_t pkg_min_seq = 0, pkg_go_min = 0;
    uint16_t screen_w = 0, screen_h = 0, backdrop_w = 0, backdrop_h = 0;
    uint32_t idle_ms = (uint32_t)proto::keepaliveIdleMs, busy_ms = (uint32_t)proto::keepaliveBusyMs;
    uint64_t features = 0, features2 = 0;
    uint32_t lib_rev = 0, settings_rev = 0, snap_rev = 0;
    std::vector<LinkEqSlot> eq_slots;
    std::vector<uint8_t> band_types;
    std::vector<std::string> phone_mime;
    uint32_t phone_max_rate = 0;
    uint8_t phone_max_bits = 0;
    std::vector<LinkSvcInfo> services;
    std::string bind_token;
    uint64_t boot_id = 0;
    std::string web_nonce, web_id;
    bool web_account = false, web_usb_setup = false, logs = false, web_internal = false, web_no_net = false,
         web_sync = false;
    bool playlists_off = false;
    uint32_t book_max = 0;
    std::vector<LinkAboutLine> about;
};

struct LinkCommand {
    uint8_t type = 0, flags = 0;
    uint16_t seq = 0;
    uint32_t ctr = 0;
    LinkBody body;
    bool deferred = false, sealed = false;

    bool want() const { return flags & proto::flagWant; }
};

struct LinkAnswer {
    enum Kind : uint8_t { Reply, Error, Timeout, Closed };
    uint8_t type = 0;
    uint16_t seq = 0;
    Kind kind = Reply;
    uint8_t code = 0;
    bool other = false;
    LinkBody body;
};

struct LinkRead {
    enum Kind : uint8_t { Reply, Error, Timeout, Closed };
    uint16_t seq = 0;
    Kind kind = Reply;
    uint8_t code = 0;
    bool cancelled = false;
    uint64_t offset = 0, size = 0;
    int64_t issued = 0;
    std::string data;
};

class LinkSeal {
public:
    virtual ~LinkSeal() {}
    virtual bool check(uint32_t ctr, const std::string& frame, const std::string& mac) = 0;
    virtual bool held() const = 0;
};

class LinkHandler {
public:
    virtual ~LinkHandler() {}
    virtual void hello(LinkHello&, uint64_t) {}
    virtual void command(LinkCommand& c, int64_t now) = 0;
};

class LinkSession {
public:
    LinkSession(int fd, const LinkHello& hello, LinkHandler* handler, int64_t now);
    ~LinkSession();
    LinkSession(const LinkSession&) = delete;
    LinkSession& operator=(const LinkSession&) = delete;

    int tick(int64_t now);
    int64_t quiet_until(int64_t now) const;
    int64_t dead_at(int64_t now, int64_t iv) const;
    void hold_tx(bool on) { tx_hold_ = on; }
    void flush(int64_t now)
    {
        if (fd_ >= 0)
            write(now);
    }
    bool want_write() const { return !out_.empty(); }
    bool reading() const { return !held(); }
    size_t staged() const { return staged_; }
    const std::vector<uint8_t>& stage_buf() const { return stage_; }
    void hold_read(bool held, int64_t now);
    void pause_reads(bool paused, int64_t now);
    bool open() const { return open_ && !closing_ && fd_ >= 0; }
    bool listening() const { return fd_ >= 0 && !closing_ && !held(); }
    bool closed() const { return fd_ < 0; }
    bool ending() const { return fd_ < 0 || closing_; }
    const std::string& why() const { return why_; }
    int fd() const { return fd_; }
    size_t queued() const { return queued_; }
    uint32_t interval(int64_t now) const;
    int64_t hold_until(int64_t now, int64_t work_ms) const;
    int64_t worked() const { return work_at_; }
    int64_t heard() const { return last_rx_; }
    bool idle() const;

    bool push(uint8_t type, const LinkWriter& body, int64_t now);
    void keep_last(uint8_t type);
    uint16_t ask(uint8_t type, const LinkWriter& body, int64_t now, int64_t timeout_ms = proto::requestTimeoutMs);
    bool asking() const { return ask_.type != 0; }
    void drop_ask() { ask_ = {0, 0, 0}; }
    bool app_has(uint8_t type) const;
    bool app_bit(int bit) const;
    bool app_bit2(int bit) const { return (app_features2_ >> bit) & 1; }
    bool app_offer(int bit) const { return (app_offer_ >> bit) & 1; }
    bool offered(int bit) const;
    uint16_t app_minor() const { return app_minor_; }
    bool can_ask(uint8_t type) const;
    bool take_answer(LinkAnswer& out);
    bool can_read() const;
    uint16_t read(uint64_t file, uint64_t rev, uint64_t offset, uint32_t len, int64_t now);
    bool cancel(const std::vector<uint16_t>& seqs, int64_t now);
    size_t reads_open() const { return reads_.size(); }
    uint64_t landed() const { return landed_; }
    bool read_ready() const { return !reads_done_.empty(); }
    bool take_read(LinkRead& out);
    bool reply(const LinkCommand& c, const LinkWriter& body, int64_t now);
    void started(const LinkCommand& c, int64_t now);
    bool owes(const LinkCommand& c) const;
    bool fail(const LinkCommand& c, uint8_t code, const std::string& text, int64_t now,
              const std::vector<std::string>& refused = {}, const char* detail = nullptr, bool copy = false,
              const std::string& held = "");
    bool again(const LinkCommand& c, bool error, const std::vector<uint8_t>& body, int64_t now);
    void bye(uint8_t reason, int64_t now);
    void abort_image(uint8_t code, int64_t now);
    void set_busy(bool busy, int64_t now);
    void close(const std::string& why);
    void on_close(std::function<void(int)> f) { closer_ = std::move(f); }
    void on_frame(std::function<void(const LinkFrame&)> f) { framed_ = std::move(f); }
    void on_answer(std::function<void(const LinkCommand&, bool, const std::vector<uint8_t>&)> f)
    {
        answered_ = std::move(f);
    }
    void web();
    void web_left(int64_t ms, int64_t now);
    void web_seal(std::unique_ptr<LinkSeal> seal) { seal_ = std::move(seal); }
    void web_authed() { authed_ = true; }
    bool web_pending() const { return web_ && !authed_; }
    bool web_waiting() const { return seal_wait_; }

private:
    struct Out {
        uint8_t type;
        bool reply;
        std::vector<uint8_t> bytes;
        size_t sent = 0, stamp = 0;
        bool keep = false;
    };
    struct Open {
        uint8_t type;
        uint16_t seq;
        int64_t deadline, at;
    };
    struct Read {
        uint16_t seq;
        uint64_t offset;
        int64_t issued, deadline;
        bool cancelled;
    };
    struct Image {
        bool active = false, aborted = false;
        std::string name;
        uint32_t total = 0, next = 0;
        uint16_t seq = 0;
    };

    void read(int64_t now);
    bool feed(const uint8_t* p, size_t n, int64_t now);
    void stage(int64_t now);
    void unstage();
    void write(int64_t now);
    void shut();
    void timers(int64_t now);
    void gate_time(int64_t now);
    void frame(LinkFrame& f, int64_t now);
    void hello(LinkCommand& c, int64_t now);
    void dispatch(LinkCommand& c, int64_t now);
    bool gated(const LinkCommand& c) const;
    void unseal(LinkCommand& c, int64_t now);
    bool held() const { return read_held_ || seal_wait_; }
    bool image(LinkCommand& c, int64_t now);
    void send(uint8_t type, uint8_t flags, uint16_t seq, const std::vector<uint8_t>& body, int64_t now,
              size_t stamp = 0);
    bool answer(const LinkCommand& c, uint8_t flags, const std::vector<uint8_t>& body, int64_t now);
    uint16_t next_seq();
    bool busy(int64_t now) const;
    bool has(uint8_t type) const;
    void mode(int64_t now);
    void abort_push(uint8_t code, int64_t now);
    void end_ask(LinkAnswer::Kind k, uint8_t code, LinkBody body = {});
    void end_reads();
    void freeze(int64_t now);
    void stream_reply(LinkFrame& f, LinkCommand& c);

    int fd_;
    LinkHello hello_;
    LinkHandler* handler_;
    LinkReader reader_;
    std::deque<Out> out_;
    std::vector<Open> opens_;
    Open ask_ = {0, 0, 0};
    std::deque<LinkAnswer> answers_;
    std::vector<Read> reads_;
    std::deque<LinkRead> reads_done_;
    std::vector<uint8_t> stage_;
    size_t staged_ = 0;
    uint64_t app_features_ = 0, app_features2_ = 0, app_offer_ = 0, landed_ = 0;
    uint16_t app_minor_ = 0;
    Image img_;
    size_t queued_ = 0;
    uint16_t seq_ = 0;
    bool open_ = false, closing_ = false, busy_ = false, fast_ = false, read_held_ = false, reads_paused_ = false,
         tx_hold_ = false;
    int64_t frozen_at_ = -1, work_at_ = -1, wrote_at_ = -1;
    int64_t start_, last_rx_, last_ping_ = -1, asked_ = -1, last_tx_, anchor_, closing_at_ = 0, busy_since_ = -1;
    std::string why_;
    std::function<void(int)> closer_;
    std::function<void(const LinkFrame&)> framed_;
    std::function<void(const LinkCommand&, bool, const std::vector<uint8_t>&)> answered_;
    std::unique_ptr<LinkSeal> seal_;
    LinkCommand sealed_;
    uint32_t ctr_ = 0;
    bool web_ = false, authed_ = false, seal_wait_ = false;
    int64_t gate_left_ = 0, gate_at_ = 0;
};

}
