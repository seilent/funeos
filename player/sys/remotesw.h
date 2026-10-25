#pragma once
#include <fcntl.h>
#include <string>
#include <unistd.h>

namespace fd {

class RemoteSw {
public:
    void open(const std::string& path, const std::string& ours)
    {
        path_ = path;
        last_ = -1;
        if (path_.empty())
            return;
        if (ours.empty() || access(ours.c_str(), F_OK) != 0) {
            path_.clear();
            return;
        }
        int f = ::open(path_.c_str(), O_RDONLY | O_CLOEXEC);
        if (f < 0) {
            path_.clear();
            return;
        }
        char b[4] = {};
        ssize_t n = read(f, b, sizeof b - 1);
        ::close(f);
        if (n > 0 && (b[0] == '1' || (b[0] == 'o' && b[1] == 'n')))
            last_ = 1;
        else if (n > 0 && (b[0] == '0' || (b[0] == 'o' && b[1] == 'f')))
            last_ = 0;
    }
    void set(bool on)
    {
        if (path_.empty() || on == last_ || (last_ < 0 && on)) {
            if (last_ < 0)
                last_ = on;
            return;
        }
        int f = ::open(path_.c_str(), O_WRONLY | O_CLOEXEC);
        if (f < 0) {
            path_.clear();
            return;
        }
        ssize_t want = on ? 2 : 3;
        if (write(f, on ? "on" : "off", want) == want)
            last_ = on;
        ::close(f);
    }

private:
    std::string path_;
    int last_ = -1;
};

}
