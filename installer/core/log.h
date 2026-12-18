#pragma once
#include <cstdio>
#include <deque>
#include <string>
#include <vector>

#include "clock.h"
#include "scrub.h"

namespace fd::inst {

constexpr size_t kLogTail = 400;

class Log {
public:
    explicit Log(Clock& c);
    ~Log();
    Log(const Log&) = delete;
    Log& operator=(const Log&) = delete;
    bool open(const std::string& path);
    void line(const std::string& text, bool kept = false);
    void say(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
    void add_key(const std::string& key);
    void add_folder(const std::string& dir);
    void add_record(const std::string& key, const std::string& value);
    void retag(const std::string& data, const std::string& key);
    const std::string& path() const { return path_; }
    const std::deque<std::string>& tail() const { return tail_; }
    std::deque<std::string> lines() const;

private:
    void take(const std::string& raw);
    void rescrub();
    void tidy(const std::string& dir);
    bool rename_log(const std::string& dir, const std::string& name, const std::string& base, int seq, std::string& at);
    bool scrub_file(const std::string& path, const std::string& key, std::string& why);

    Clock& clock_;
    FILE* f_ = nullptr;
    std::string path_, tidied_;
    bool grew_ = false;
    std::deque<std::string> tail_;
    std::vector<std::string> kept_;
    ScrubSeed seed_;
    Scrub scrub_;
};

std::string log_path(const std::string& data, int64_t unix_s, const std::string& serial);
bool log_marked(const std::string& path);

}
