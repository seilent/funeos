#pragma once
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <unistd.h>

namespace fd {

class RemoteSw {
public:
    void open(const std::string& path)
    {
        path_ = path;
        last_ = -1;
        if (path_.empty())
            return;
        int f = ::open(path_.c_str(), O_RDONLY | O_CLOEXEC);
        if (f < 0) {
            fail(strerror(errno));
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
            fail(strerror(errno));
            return;
        }
        ssize_t want = on ? 2 : 3;
        ssize_t n = write(f, on ? "on" : "off", want);
        int err = errno;
        ::close(f);
        if (n != want) {
            fail(n < 0 ? strerror(err) : "short write");
            return;
        }
        last_ = on;
    }

private:
    void fail(const char* why)
    {
        fprintf(stderr, "funeos: remote switch %s failed: %s\n", path_.c_str(), why);
        path_.clear();
    }

    std::string path_;
    int last_ = -1;
};

}
