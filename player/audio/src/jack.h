#pragma once
#include <cstdint>
#include <string>

namespace fa {

enum class JackRead : uint8_t { In, Out, Unknown };

class Headset {
public:
    ~Headset();
    bool open(const std::string& state_path, int event_fd = -2);
    int fd() const { return fd_; }
    int state() const { return state_; }
    bool handle();
    bool reread();
    bool take_dip();

private:
    std::string path_;
    std::string event_, devpath_;
    int fd_ = -1;
    int state_ = -1;
    bool dip_ = false;
};

}
