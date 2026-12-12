#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <sys/types.h>
#include <vector>

namespace fd {

constexpr size_t kCtlLineMax = 256;
constexpr size_t kCtlConnsMax = 4;
constexpr size_t kCtlSlotsMax = 8;
#if FD_DEVCTL
constexpr size_t kDevReserve = 16384;
constexpr int64_t kDevWaitMaxMs = 60000;
constexpr char kDevSock[] = "devctl.sock";
#endif
constexpr int64_t kCtlLateMs = 800;
constexpr int64_t kCtlDeadlineMs = 1000;
constexpr int64_t kCtlRetryMs = 1000;
constexpr int kCtlReplyMs = 1000;

enum class CtlCmd : uint8_t { Overlay, Hide, Blank, Wake, Menu, Leave, Switched, Unknown };
enum class SwitchResult : uint8_t { Ok, Failed, Cancelled, Dropped };

struct CtlReq {
    CtlCmd cmd = CtlCmd::Unknown;
    std::string target;
    SwitchResult result = SwitchResult::Ok;
    bool late = false;
    bool lit = false;
};

bool ctl_target(const std::string& t);
CtlReq ctl_parse(const std::string& line);
std::string ctl_socket(const std::string& run_dir, const char* xdg_runtime);

class CtlServer {
public:
    explicit CtlServer(const char* name = "ctl.sock", size_t slots = kCtlConnsMax, int64_t deadline_ms = kCtlDeadlineMs)
        : name_(name), slots_(slots < kCtlSlotsMax ? slots : kCtlSlotsMax), deadline_(deadline_ms)
    {
    }
    ~CtlServer() { close(); }
    CtlServer(const CtlServer&) = delete;
    CtlServer& operator=(const CtlServer&) = delete;

    bool open(const std::string& run_dir, std::string& err);
    void close();
    int fd() const { return fd_; }
    const std::string& path() const { return path_; }
    int accept(int64_t now);
    bool owns(int fd) const;
    bool read(int fd, int64_t now, CtlReq& out);
    int read_raw(int fd, char* buf, size_t cap, size_t& n);
    bool reply(int fd, const std::string& text);
    bool answer(int fd, const char* text, size_t n, bool keep);
    void extend(int fd, int64_t until);
    void drop(int fd);
    void expire(int64_t now, const std::function<void(int fd)>& late = nullptr);
    int64_t next_at() const;

private:
    struct Conn {
        int fd;
        int64_t at, due;
    };

    const char* name_;
    size_t slots_;
    int64_t deadline_;
    int fd_ = -1;
    dev_t dev_ = 0;
    ino_t ino_ = 0;
    std::string path_;
    std::vector<Conn> conns_;
};

int ctl_send(const std::string& sock, const std::string& line, std::string& reply, int wait_ms = kCtlReplyMs);

}
