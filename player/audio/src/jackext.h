#pragma once
#include <string>

namespace fa {

class ExtconJack {
public:
    ~ExtconJack();
    bool open(const std::string& spec, int event_fd = -2);
    int fd() const { return fd_; }
    int state() const { return state_; }
    const std::string& node() const { return node_; }
    bool handle();
    bool reread();

private:
    bool find();

    std::string dir_, name_, node_;
    int fd_ = -1;
    int state_ = -1;
};

}
