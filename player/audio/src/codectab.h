#pragma once
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <unistd.h>
#include <vector>

namespace fa {

inline size_t read_to_end(const char* path, std::vector<char>& buf)
{
    int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    size_t n = 0;
    ssize_t r;
    char rest[256];
    while ((r = n < buf.size() ? read(fd, buf.data() + n, buf.size() - n) : read(fd, rest, sizeof rest)) > 0)
        n += size_t(r);
    ::close(fd);
    return n;
}

inline std::string first_line(const char* path)
{
    std::vector<char> buf(512);
    size_t n = std::min(read_to_end(path, buf), buf.size());
    const char* b = buf.data();
    const char* end = static_cast<const char*>(memchr(b, '\n', n));
    return end ? std::string(b, end) : std::string();
}

inline bool load_codec_table(const char* src, const char* port, size_t bytes, bool pinned)
{
    std::vector<char> buf(bytes + 1);
    if (read_to_end(src, buf) != bytes)
        return false;
    if (!pinned) {
        std::vector<char> cur(bytes + 1);
        if (read_to_end(port, cur) != bytes - 8)
            return false;
    }
    int out = ::open(port, O_WRONLY | O_CLOEXEC);
    if (out < 0)
        return false;
    bool ok = write(out, buf.data(), bytes) == ssize_t(bytes);
    ::close(out);
    return ok;
}

}
