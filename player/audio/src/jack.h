#pragma once
#include <string>

namespace fa {

class Headset {
public:
    ~Headset();
    bool open(const std::string& state_path, int event_fd = -2);
    int fd() const { return fd_; }
    int state() const { return state_; }
    bool handle();
    bool reread();

private:
    std::string path_;
    int fd_ = -1;
    int state_ = -1;
};

}
