#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <utility>

#include "../core/clock.h"
#include "../core/logevent.h"
#include "sleep.h"

namespace fd {

constexpr size_t kTailPiece = 16 * 1024, kTailCap = 64 * 1024;

class LogTail {
public:
    LogTail(std::string log, std::string path) : log_(std::move(log)), path_(std::move(path)) {}

    void put(const char* why)
    {
        struct stat now{}, was{};
        int fd = open_log(log_, now);
        if (fd < 0)
            return;
        std::string text;
        size_t left = 0;
        off_t from = 0;
        if (now.st_ino == ino_) {
            from = std::min(at_, now.st_size);
        } else if (int old = ino_ ? open_log(log_ + ".1", was) : -1; old >= 0) {
            if (was.st_ino == ino_)
                add(old, at_, was.st_size, text, left);
            ::close(old);
        }
        add(fd, from, now.st_size, text, left);
        ::close(fd);
        if (text.size() > kTailPiece) {
            left += text.size() - kTailPiece;
            text.erase(0, text.size() - kTailPiece);
        }
        size_t end = text.rfind('\n');
        if (end == std::string::npos)
            return;
        off_t at = std::max<off_t>(0, now.st_size - (off_t)(text.size() - end - 1));
        text.resize(end);
        if (size_t n = left ? text.find('\n') : std::string::npos; n != std::string::npos) {
            left += n + 1;
            text.erase(0, n + 1);
        }
        std::string head = "tail " + std::to_string(time(nullptr)) + " up " +
                           std::to_string(clock_ms(CLOCK_BOOTTIME) / 1000) + " " + why;
        if (left)
            head += ", " + std::to_string(left) + " bytes left out";
        struct stat st{};
        if (stat(path_.c_str(), &st) == 0 && (size_t)st.st_size >= kTailCap)
            rename(path_.c_str(), (path_ + ".1").c_str());
        if (!capped_append(path_, head + "\n" + text, kTailCap, 0600)) {
            if (!failed_)
                log_event("funeos: log tail not written to %s\n", path_.c_str());
            failed_ = true;
            return;
        }
        failed_ = false;
        ino_ = now.st_ino;
        at_ = at;
    }

private:
    static int open_log(const std::string& path, struct stat& st)
    {
        int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (fd >= 0 && (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))) {
            ::close(fd);
            fd = -1;
        }
        return fd;
    }

    static void add(int fd, off_t from, off_t to, std::string& text, size_t& left)
    {
        off_t start = std::max(from, to - (off_t)kTailPiece);
        if (start >= to)
            return;
        left += (size_t)(start - from);
        std::string part((size_t)(to - start), '\0');
        ssize_t n = pread(fd, part.data(), part.size(), start);
        part.resize(n > 0 ? (size_t)n : 0);
        text += part;
    }

    std::string log_, path_;
    ino_t ino_ = 0;
    off_t at_ = 0;
    bool failed_ = false;
};

}
