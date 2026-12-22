#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <sys/types.h>

#include "../board/board.h"
#include "../svc/spawn.h"
#include "../ui/webmodel.h"

namespace fd {

class LinkServer;
class Persist;
class WebAuth;
struct WebOp;

constexpr int kWebPort = 80;
constexpr int64_t kWebBindMs = 2000;
constexpr int64_t kWebBindStepMs = 100;
constexpr int64_t kWebStopMs = 2000;
constexpr int64_t kWebSaveStepMs = 50;
constexpr int64_t kWebDropMs = 5000;
constexpr int kWebCtlBatch = 8;
constexpr int kWebSockBuf = 65536;
constexpr uint64_t kWebHelperAs = 16ull << 20;
constexpr const char* kWebHelperExe = "/usr/libexec/funeos-web/funeos-web";
constexpr const char* kWebHelperRoot = board::kWebRoot;

static_assert(board::kWebPeers == 0 || board::kWebId > 0,
              "a board with web peers runs funeos-web as its kWebId, never as root");
static_assert(board::kWebPeers == 0 || board::kExecveat || web_in_root(kWebHelperExe, kWebHelperRoot),
              "a board with web peers and no execveat keeps funeos-web one name under its kWebRoot");

class WebStreams {
public:
    virtual ~WebStreams() {}
    virtual bool stream_open(const std::string& id, int fd, uint64_t size, const std::string& ip,
                             const std::string& mime) = 0;
    virtual void stream_end(const std::string& id) = 0;
    virtual void streams_drop() = 0;
    virtual bool streams_dropped() const = 0;
    virtual pid_t streams_pid() const = 0;
};

class WebOps {
public:
    virtual ~WebOps() {}
    virtual pid_t spawn(SvcSpawn& s) { return svc_spawn(s); }
    virtual bool reap(pid_t pid, int* st);
    virtual void signal(pid_t pid, int sig);
    virtual int listen(const std::string& ip, const std::string& dev, int port);
    virtual int sockopt(int fd, int opt, int value);
};

struct WebHostOptions {
    std::string dir, exe = kWebHelperExe, root = kWebHelperRoot, fail;
    int log = 2, port = kWebPort, epoll = -1;
    uid_t uid = 0;
    gid_t gid = 0;
    bool drop = true;
    Persist* persist = nullptr;
    WebOps* ops = nullptr;
    std::function<void(bool)> hold;
};

class WebHost : public WebSend, public WebStreams {
public:
    WebHost(LinkServer& link, WebHostOptions o);
    ~WebHost() override;
    WebHost(const WebHost&) = delete;
    WebHost& operator=(const WebHost&) = delete;

    void tick(const WebWant& w, int64_t now);
    void ctl_read(int64_t now);
    void on_child(int64_t now);
    void shutdown(int64_t now);
    int ctl_fd() const { return ctl_; }
    int listen_fd() const { return lfd_; }
    pid_t pid() const { return pid_; }
    int64_t next_at(int64_t now) const;
    void model(WebModel& m);
    const WebAuth* auth() const { return auth_.get(); }
    const std::string& address() const { return address_; }
    uint32_t builds() const { return builds_; }

    void arm() override;
    void page(bool open) override;
    void answer(uint32_t gen, bool ok, int64_t now) override;
    void forget(uint32_t id, int64_t now) override;
    void forget_all(int64_t now) override;
    void drop_account(int64_t now) override;
    void save() override;
    WebAnswer empty_trash(const std::vector<uint32_t>& ids, uint64_t card) override;
    WebAnswer restore_all() override;
    std::vector<uint32_t> trash_ids(WebTrash& sum) override;
    void remote(const WebRemote& r, int64_t now) override;

    bool stream_open(const std::string& id, int fd, uint64_t size, const std::string& ip,
                     const std::string& mime) override;
    void stream_end(const std::string& id) override;
    void streams_drop() override;
    bool streams_dropped() const override { return !dropping_; }
    pid_t streams_pid() const override { return dropping_ ? pid_ : 0; }

private:
    void opened();
    bool ready() const;
    void start(const std::string& ip, const std::string& dev, const std::string& usb_host, int64_t now);
    void stop(int64_t now);
    void reap(int64_t now);
    void exited(int st, int64_t now);
    void fault(const std::string& why, int64_t now, const char* detail = nullptr);
    void latch(const std::string& why);
    void close_ctl();
    void close_listen();
    void admit(const std::string& ip, int64_t now);
    bool reply(const char* msg, int fd);

    LinkServer& link_;
    WebHostOptions o_;
    WebOps own_ops_;
    WebOps* ops_;
    std::unique_ptr<WebAuth> auth_;
    std::shared_ptr<WebOp> saved_;
    std::string ip_, dev_, address_, busy_ip_;
    uint32_t opening_ = 0, builds_ = 0;
    int lfd_ = -1, afd_ = -1, ctl_ = -1;
    pid_t pid_ = 0;
    bool held_ = false, stopping_ = false, killed_ = false, running_ = false, sticky_ = false, dropping_ = false;
    bool late_ = false, radio_ = false, latched_ = false, serve_usb_ = false, served_ = false, reap_noted_ = false;
    int drops_ = 0;
    int64_t kill_at_ = -1, bind_from_ = -1, bind_at_ = -1, drop_at_ = -1, last_ = 0;
};

std::string web_exit_text(int st);
std::string web_hex(const std::string& raw);

}
