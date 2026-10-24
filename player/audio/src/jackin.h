#pragma once
#include <string>

namespace fa {

class InputJack {
public:
    ~InputJack();
    bool open(const std::string& name, int event_fd = -2);
    int fd() const { return fd_; }
    int state() const { return state_; }
    bool handle();
    bool reread();

private:
    bool find();
    bool read_switch();

    std::string name_;
    int fd_ = -1;
    int state_ = -1;
    bool scan_ = false;
};

}
