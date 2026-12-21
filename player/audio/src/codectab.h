#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <unistd.h>
#include <vector>
#include "../../lib/md5.h"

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

enum class TableLoad { Failed, Written, Unmarked, Kept };

inline TableLoad load_codec_table(const char* src, const char* port, size_t bytes, bool pinned, const char* mark)
{
    std::vector<char> buf(bytes + 1);
    if (read_to_end(src, buf) != bytes)
        return TableLoad::Failed;
    fd::Md5 sum;
    sum.update(buf.data(), bytes);
    std::string line = sum.hex() + " " + port;
    if (first_line(mark) == line)
        return TableLoad::Kept;
    if (!pinned) {
        std::vector<char> cur(bytes + 1);
        if (read_to_end(port, cur) != bytes - 8)
            return TableLoad::Failed;
    }
    int out = ::open(port, O_WRONLY | O_CLOEXEC);
    if (out < 0)
        return TableLoad::Failed;
    bool ok = write(out, buf.data(), bytes) == ssize_t(bytes);
    ::close(out);
    if (!ok)
        return TableLoad::Failed;
    line += '\n';
    std::string tmp = std::string(mark) + ".tmp";
    int f = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (f < 0)
        return TableLoad::Unmarked;
    bool w = write(f, line.data(), line.size()) == ssize_t(line.size());
    ::close(f);
    if (w && rename(tmp.c_str(), mark) == 0)
        return TableLoad::Written;
    unlink(tmp.c_str());
    return TableLoad::Unmarked;
}

}
