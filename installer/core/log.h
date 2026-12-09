#pragma once
#include <cstdio>
#include <deque>
#include <string>
#include <vector>

#include "clock.h"

namespace fd::inst {

constexpr size_t kLogTail = 400;

class Log {
public:
    explicit Log(Clock& c) : clock_(c) {}
    ~Log();
    Log(const Log&) = delete;
    Log& operator=(const Log&) = delete;
    bool open(const std::string& path);
    void line(const std::string& text, bool kept = false);
    void say(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
    const std::string& path() const { return path_; }
    const std::deque<std::string>& tail() const { return tail_; }
    std::deque<std::string> lines() const;

private:
    Clock& clock_;
    FILE* f_ = nullptr;
    std::string path_;
    std::deque<std::string> tail_;
    std::vector<std::string> kept_;
};

std::string log_path(const std::string& data, int64_t unix_s, const std::string& serial);

}
