#pragma once
#include <cstddef>
#include <string>

namespace fd {

struct Uevent {
    std::string action, subsystem, devname, devtype, supply, usb_state, hold;
};

bool parse_uevent(const char* buf, size_t n, Uevent& out);

class UeventSocket {
public:
    ~UeventSocket();
    bool open();
    int fd() const { return fd_; }
    bool next(Uevent& e);
    bool lost();

private:
    int fd_ = -1;
    bool lost_ = false;
};

}
