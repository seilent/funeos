#include "logstream.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <poll.h>
#include <set>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include <zlib.h>

#include "../board/board.h"
#include "../bt/spawn.h"
#include "../core/clock.h"
#include "../lib/util.h"
#include "update.h"
#include "wall.h"

namespace fd {

namespace {

constexpr size_t kHoldBytes = 65536, kReadBytes = 16384, kHeadMax = 160, kTextMax = 4096, kFilesMax = 512;
constexpr uint32_t kFileMax = 1u << 20, kSetMax = 27u << 20;
constexpr int64_t kRunMs = 300000, kPullMs = 30000, kTermMs = 5000;
constexpr int kLevel = 3, kWindowBits = 13, kMemLevel = 5;

void le(std::string& s, uint32_t v, int n)
{
    for (int i = 0; i < n; i++)
        s.push_back((char)(v >> (8 * i)));
}

bool number(const std::string& s, uint32_t& v)
{
    if (s.empty() || s.size() > 7 || !std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return false;
    v = (uint32_t)strtoul(s.c_str(), nullptr, 10);
    return true;
}

bool plain(const std::string& name)
{
    size_t at = 0;
    for (int parts = 1; parts <= 3; parts++) {
        size_t slash = name.find('/', at);
        std::string p = name.substr(at, slash == std::string::npos ? std::string::npos : slash - at);
        if (p.empty() || p == "." || p == ".." || !std::all_of(p.begin(), p.end(), [](char c) {
                return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
                       c == '_' || c == '-';
            }))
            return false;
        if (slash == std::string::npos)
            return true;
        at = slash + 1;
    }
    return false;
}

void close_fd(int& fd)
{
    if (fd >= 0)
        ::close(fd);
    fd = -1;
}

bool ended(pid_t pid, int& st)
{
    pid_t w;
    while ((w = waitpid(pid, &st, WNOHANG)) < 0 && errno == EINTR) {
    }
    if (w < 0)
        st = -1;
    return w != 0;
}

void end_group(pid_t pid)
{
    int st = 0;
    bool gone = false;
    ::kill(-pid, SIGTERM);
    int64_t until = clock_ms(CLOCK_MONOTONIC) + kTermMs;
    while (!(gone = ended(pid, st)) && clock_ms(CLOCK_MONOTONIC) < until)
        usleep(10000);
    ::kill(-pid, SIGKILL);
    while (!gone && waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
}

}

struct LogZip {
    LogZip()
    {
        std::tm w = wall_tm((int64_t)time(nullptr));
        if (w.tm_year >= 80 && w.tm_year < 208) {
            date = (uint32_t)((w.tm_year - 80) << 9 | (w.tm_mon + 1) << 5 | w.tm_mday);
            clock = (uint32_t)(w.tm_hour << 11 | w.tm_min << 5 | w.tm_sec / 2);
        }
        ok = deflateInit2(&z, kLevel, Z_DEFLATED, -kWindowBits, kMemLevel, Z_DEFAULT_STRATEGY) == Z_OK;
    }
    ~LogZip() { deflateEnd(&z); }
    LogZip(const LogZip&) = delete;
    LogZip& operator=(const LogZip&) = delete;

    void open(const std::string& name, uint32_t bytes, std::string& out)
    {
        dir_name = name;
        size = left = bytes;
        head = at;
        packed = 0;
        sum = ::crc32(0, nullptr, 0);
        std::string h;
        le(h, 0x04034b50, 4);
        meta(h);
        le(h, 0, 4);
        le(h, 0, 4);
        le(h, 0, 4);
        le(h, (uint32_t)name.size(), 2);
        le(h, 0, 2);
        h += name;
        at += (uint32_t)h.size();
        out += h;
    }

    bool data(const char* p, size_t n, bool end, std::string& out)
    {
        sum = ::crc32(sum, (const Bytef*)p, (uInt)n);
        left -= (uint32_t)n;
        z.next_in = (Bytef*)const_cast<char*>(p);
        z.avail_in = (uInt)n;
        for (;;) {
            char b[4096];
            z.next_out = (Bytef*)b;
            z.avail_out = sizeof b;
            int r = deflate(&z, end ? Z_FINISH : Z_NO_FLUSH);
            size_t made = sizeof b - z.avail_out;
            out.append(b, made);
            packed += (uint32_t)made;
            at += (uint32_t)made;
            if (r == Z_STREAM_END)
                return true;
            if (r != Z_OK && r != Z_BUF_ERROR)
                return false;
            if (z.avail_out)
                return !end;
        }
    }

    bool close(std::string& out)
    {
        std::string t;
        le(t, 0x08074b50, 4);
        sizes(t);
        at += (uint32_t)t.size();
        out += t;
        le(dir, 0x02014b50, 4);
        le(dir, 20, 2);
        meta(dir);
        sizes(dir);
        le(dir, (uint32_t)dir_name.size(), 2);
        le(dir, 0, 2);
        le(dir, 0, 2);
        le(dir, 0, 2);
        le(dir, 0, 2);
        le(dir, 0, 4);
        le(dir, head, 4);
        dir += dir_name;
        files++;
        return deflateReset(&z) == Z_OK;
    }

    std::string directory() const
    {
        std::string d = dir;
        le(d, 0x06054b50, 4);
        le(d, 0, 2);
        le(d, 0, 2);
        le(d, files, 2);
        le(d, files, 2);
        le(d, (uint32_t)dir.size(), 4);
        le(d, at, 4);
        le(d, 0, 2);
        return d;
    }

    void meta(std::string& s) const
    {
        le(s, 20, 2);
        le(s, 8, 2);
        le(s, Z_DEFLATED, 2);
        le(s, clock, 2);
        le(s, date, 2);
    }

    void sizes(std::string& s) const
    {
        le(s, (uint32_t)sum, 4);
        le(s, packed, 4);
        le(s, size, 4);
    }

    z_stream z{};
    std::string line, dir, dir_name;
    std::set<std::string> names;
    uLong sum = 0;
    uint32_t size = 0, left = 0, packed = 0, head = 0, at = 0, files = 0, total = 0, date = 33, clock = 0;
    bool ok = false, inside = false, end = false;
};

LogStream::~LogStream() { stop(); }

bool LogStream::offered()
{
    static const bool has = board::kHasWifi && board::kWebPeers > 0 && board::kLogCopy != board::LogCopy::None &&
                            logs_form("logs_out()");
    return has;
}

bool LogStream::start()
{
    if (!offered() || live())
        return false;
    stop();
    cancel_ = false;
    buf_.clear();
    last_ = failed_ = busy_ = false;
    live_ = true;
    pulled_at_ = clock_ms(CLOCK_MONOTONIC);
    end_at_ = pulled_at_ + kRunMs;
    th_ = std::thread([this] { run(); });
    return true;
}

void LogStream::cancel()
{
    cancel_ = true;
    cv_.notify_all();
}

void LogStream::stop()
{
    cancel();
    if (th_.joinable())
        th_.join();
}

void LogStream::settle(const std::atomic<bool>& give_up)
{
    std::unique_lock<std::mutex> l(mu_);
    while (live_ && !give_up.load())
        cv_.wait_for(l, std::chrono::milliseconds(100));
}

bool LogStream::live() const
{
    std::lock_guard<std::mutex> l(mu_);
    return live_;
}

bool LogStream::busy() const
{
    std::lock_guard<std::mutex> l(mu_);
    return busy_;
}

LogStream::Pull LogStream::pull(size_t max, std::string& out)
{
    std::lock_guard<std::mutex> l(mu_);
    pulled_at_ = clock_ms(CLOCK_MONOTONIC);
    if (last_ && buf_.empty() && !failed_) {
        out.clear();
        return Pull::Last;
    }
    if (failed_ || cancel_.load() || (!live_ && buf_.empty()))
        return Pull::Failed;
    if (buf_.size() < max && !last_)
        return Pull::Wait;
    size_t n = std::min(max, buf_.size());
    out.assign(buf_, 0, n);
    buf_.erase(0, n);
    cv_.notify_all();
    return last_ && buf_.empty() ? Pull::Last : Pull::Piece;
}

bool LogStream::over() const
{
    int64_t now = clock_ms(CLOCK_MONOTONIC);
    return cancel_.load() || now >= end_at_ || now - pulled_at_ >= kPullMs;
}

bool LogStream::put(const std::string& s, bool last)
{
    std::unique_lock<std::mutex> l(mu_);
    for (size_t at = 0; at < s.size();) {
        if (over())
            return false;
        size_t n = std::min(s.size() - at, kHoldBytes - buf_.size());
        buf_.append(s, at, n);
        at += n;
        if (!n)
            cv_.wait_for(l, std::chrono::milliseconds(100));
        else if (last && at == s.size())
            last_ = true;
    }
    return true;
}

bool LogStream::feed(int fd, LogZip& zip, std::string& why)
{
    char b[kReadBytes];
    ssize_t n = read(fd, b, sizeof b);
    if (n < 0 && errno == EINTR)
        return true;
    if (n <= 0) {
        why = "ended early";
        return false;
    }
    std::string out;
    for (size_t at = 0; at < (size_t)n;) {
        if (zip.end) {
            why = "bytes after the end";
            return false;
        }
        if (zip.inside) {
            size_t k = std::min((size_t)n - at, (size_t)zip.left);
            bool end = k == zip.left;
            if (!zip.data(b + at, k, end, out) || (end && !zip.close(out))) {
                why = "not packed";
                return false;
            }
            at += k;
            zip.inside = !end;
            continue;
        }
        char c = b[at++];
        if (c != '\n') {
            zip.line.push_back(c);
            if (zip.line.size() > kHeadMax) {
                why = "a header too long";
                return false;
            }
            continue;
        }
        std::string l;
        l.swap(zip.line);
        uint32_t v = 0;
        if (l.compare(0, 4, "end ") == 0 && number(l.substr(4), v) && v == zip.files) {
            zip.end = true;
            continue;
        }
        size_t sp = l.compare(0, 5, "file ") == 0 ? l.find(' ', 5) : std::string::npos;
        if (sp == std::string::npos || !number(l.substr(5, sp - 5), v) || !plain(l.substr(sp + 1)) || v > kFileMax ||
            zip.total + v > kSetMax || zip.files >= kFilesMax || !zip.names.insert(l.substr(sp + 1)).second) {
            why = "a header refused";
            return false;
        }
        zip.total += v;
        zip.open(l.substr(sp + 1), v, out);
        zip.inside = v > 0;
        if (!v && (!zip.data(b, 0, true, out) || !zip.close(out))) {
            why = "not packed";
            return false;
        }
    }
    if (put(out))
        return true;
    why = "stopped";
    return false;
}

void LogStream::run()
{
    lower_priority(10, true);
    int data[2] = {-1, -1}, text[2] = {-1, -1};
    pid_t pid = -1;
    LogZip zip;
    std::string said, why;
    bool sound = zip.ok && pipe2(data, O_CLOEXEC) == 0 && pipe2(text, O_CLOEXEC) == 0 &&
                 (pid = spawn({"/bin/sh", logs_helper(), "logs", "-"}, text[1], data[1])) > 0;
    if (!sound)
        why = std::string("not started, ") + strerror(errno);
    close_fd(data[1]);
    close_fd(text[1]);
    auto stopped = [this] {
        std::lock_guard<std::mutex> l(mu_);
        return over();
    };
    auto hear = [&] {
        char b[512];
        ssize_t n = read(text[0], b, sizeof b);
        if (n < 0 && errno == EINTR)
            return;
        if (n <= 0) {
            close_fd(text[0]);
            return;
        }
        said.append(b, (size_t)n);
        if (said.size() > kTextMax)
            said.erase(0, said.size() - kTextMax);
    };
    int st = 0;
    bool reaped = false;
    while (sound) {
        if (stopped()) {
            why = "stopped";
            sound = false;
            break;
        }
        if (zip.end && ended(pid, st)) {
            reaped = true;
            break;
        }
        pollfd f[2] = {{zip.end ? -1 : data[0], POLLIN, 0}, {text[0], POLLIN, 0}};
        int r = poll(f, 2, zip.end ? 20 : 100);
        if (r <= 0)
            continue;
        if (f[1].revents)
            hear();
        if (f[0].revents)
            sound = feed(data[0], zip, why);
    }
    if (sound && !(WIFEXITED(st) && WEXITSTATUS(st) == 0)) {
        why = "the helper failed";
        sound = false;
    }
    for (pollfd f{text[0], POLLIN, 0}; text[0] >= 0 && poll(&f, 1, 0) > 0;)
        hear();
    close_fd(data[0]);
    close_fd(text[0]);
    if (pid > 0 && !reaped)
        end_group(pid);
    if (sound && !put(zip.directory(), true)) {
        why = "stopped";
        sound = false;
    }
    std::string line = logs_line(said);
    std::unique_lock<std::mutex> l(mu_);
    if (sound) {
        while (!buf_.empty() && !over())
            cv_.wait_for(l, std::chrono::milliseconds(100));
        if (!buf_.empty()) {
            why = "stopped";
            sound = false;
        }
    }
    if (!sound) {
        failed_ = true;
        busy_ = line.compare(0, 13, "data dir busy") == 0;
        buf_.clear();
        fprintf(stderr, "funeos: web logs %s%s%s\n", why.c_str(), line.empty() ? "" : ", ", line.c_str());
    }
    live_ = false;
    cv_.notify_all();
}

}
