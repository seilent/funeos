#pragma once
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "index.h"

namespace fd {

class Persist {
public:
    ~Persist();
    void start();
    void stop();
    void write(const std::string& path, std::vector<uint8_t> data, const std::string& tmp = "");
    void write(const std::string& path, std::shared_ptr<const void> owner, std::vector<Segment> segs);
    void remove(const std::string& path, const std::string& keep);
    void hold(const std::string& prefix);

private:
    struct Job {
        std::string path, tmp, keep;
        bool unlink = false;
        std::vector<uint8_t> data;
        std::shared_ptr<const void> owner;
        std::vector<Segment> segs;
    };
    void push(Job j);
    void run();
    bool held(const std::string& path) const;

    std::thread th_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Job> q_;
    std::string held_, busy_;
    bool quit_ = false;
};

void remove_tmp(const std::string& dir);

}
