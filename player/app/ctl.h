#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace fd {

constexpr size_t kCtlLineMax = 256;
constexpr size_t kCtlConnsMax = 4;
constexpr int64_t kCtlLateMs = 800;
constexpr int64_t kCtlDeadlineMs = 1000;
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
    CtlServer() = default;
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
    bool reply(int fd, const std::string& text);
    void expire(int64_t now, const std::function<void(int fd)>& late = nullptr);
    int64_t next_at() const;

private:
    struct Conn {
        int fd;
        int64_t at;
    };
    void drop(int fd);

    int fd_ = -1;
    std::string path_;
    std::vector<Conn> conns_;
};

int ctl_send(const std::string& sock, const std::string& line, std::string& reply, int wait_ms = kCtlReplyMs);

}
