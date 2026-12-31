#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <sys/socket.h>
#include <utility>
#include <vector>

#include "http.h"

namespace fd::web {

constexpr size_t kBufMax = 65536;
constexpr size_t kRxMax = 8192;
constexpr int kStreamMax = 4;
constexpr int kStreamConns = 2;
constexpr int kBrowserGets = 6;
constexpr int kFileConns = 1;
constexpr int kPhotoConns = 1;
constexpr int kConnPerIp = kBrowserGets + 1 + kStreamConns + kFileConns + kPhotoConns;
constexpr int kRefuseMax = 4;
constexpr int64_t kTellRetryMs = 100;
constexpr size_t kStreamIdHex = 32;
constexpr uint64_t kServedStep = 262144;
constexpr int64_t kFileTellMs = 1000;
constexpr const char* kFileMime = "application/octet-stream";
constexpr const char* kPhotoMime = "image/jpeg";
constexpr size_t kStreamSpans = 64;
constexpr int kHeadBlocks = 64;
constexpr int kSockBuf = 65536;
constexpr int64_t kIdleMs = 30000;
constexpr int64_t kLingerMs = 1000;
constexpr int64_t kQuietMs = 1000;
constexpr int64_t kHeadMs = 5000;
constexpr int64_t kServeMs = 10000;
constexpr int64_t kStallMs = 60000;
constexpr int64_t kAcceptPauseMs = 100;

struct Limits {
    int64_t idle_ms = kIdleMs, linger_ms = kLingerMs, quiet_ms = kQuietMs, head_ms = kHeadMs, serve_ms = kServeMs;
    int64_t stall_ms = kStallMs;
    int conns = kConnPerIp;
    int (*sockopt)(int, int, int, const void*, socklen_t) = ::setsockopt;
};

class Server {
public:
    Server(int listen, int ctl, int root, std::vector<File> files, Limits lim = {}, int alias = -1);
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    bool ok() const { return ok_; }
    bool step(int timeout_ms);
    int run();
    int conns() const;
    size_t held() const;

private:
    enum class State : uint8_t { Http, Open, Ws, Closing };

    struct Conn {
        uint64_t id = 0;
        int fd = -1, link = -1, file = -1;
        uint32_t ip = 0, fd_mask = 0, link_mask = 0;
        State state = State::Http;
        std::string rx, tx, up, accept, stream;
        WsReader ws;
        uint64_t file_off = 0, file_left = 0;
        int64_t last = 0, since = 0, head_at = 0, serve_at = 0;
        bool close = false, eof = false, shut = false, link_armed = false, dead = false, shared = false;
        bool answered = false, refused = false, alias = false;
    };

    struct Stream {
        std::string id, mime;
        int fd = -1;
        uint32_t ip = 0;
        uint64_t size = 0, length = 0, head = 0, flag_at = 0, served = 0, told = 0;
        std::vector<std::pair<uint64_t, uint64_t>> got, keep;
        uint8_t flag = 0;
        bool owe = false, patch = false, file = false, save = false, open = false;
        int64_t told_at = 0;
    };

    Conn* find(uint64_t id);
    int64_t due(const Conn& c) const;
    int wait_ms(int timeout_ms) const;
    void fault(const std::string& what);
    void accept_all(int fd, bool alias);
    void listen_on(bool on);
    void admit(int s, uint32_t ip, bool alias);
    bool evict(uint32_t ip, bool same_ip);
    void ctl_read();
    void on_tcp(Conn& c, uint32_t ev);
    void on_link(Conn& c, uint32_t ev);
    void drive(Conn& c);
    bool next_request(Conn& c);
    void serve(Conn& c, const Request& r);
    void redirect(Conn& c, const Request& r);
    void serve_stream(Conn& c, const Request& r, bool head, bool close);
    Stream* stream(const std::string& id);
    bool live(const Conn& c) const;
    bool heading(const Conn& c) const;
    int spare(const Conn& c) const;
    bool ctl_stream(const std::string& msg, const std::vector<int>& fds);
    void cut(Stream& s);
    uint64_t place(const Stream& s, uint64_t at, uint64_t& run) const;
    void end_stream(const std::string& id);
    bool report(Stream& s, const std::string& msg);
    void tell(Stream& s);
    void count(Stream& s, uint64_t a, uint64_t b);
    void upgrade(Conn& c, const Request& r);
    void respond(Conn& c, int code, bool close, const char* extra = "");
    void frame(Conn& c, uint8_t op, const void* p, size_t n);
    void pump(Conn& c);
    size_t flush_up(Conn& c);
    void read_tcp(Conn& c);
    void read_link(Conn& c);
    void write_tcp(Conn& c);
    void ws_close(Conn& c, uint16_t code);
    void closing(Conn& c);
    void kill(Conn& c);
    void arm(Conn& c);
    void expire();

    int listen_, ctl_, root_, alias_, ep_ = -1;
    std::vector<File> files_;
    std::vector<bool> warned_;
    Limits lim_;
    std::string host_, host_port_, origin_, alias_host_, alias_host_port_, moved_;
    std::vector<std::unique_ptr<Conn>> conns_;
    std::vector<Stream> streams_;
    std::deque<uint64_t> opens_;
    std::vector<uint8_t> scratch_;
    uint64_t next_ = 1;
    int64_t now_ = 0, accept_at_ = 0;
    int code_ = 0, accept_err_ = 0, buf_err_ = 0;
    bool ok_ = false, stop_ = false, accept_off_ = false;
};

}
