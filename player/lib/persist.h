#pragma once
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fd {

class Persist {
public:
    ~Persist();
    void start();
    void stop();
    void write(const std::string& path, std::vector<uint8_t> data, const std::string& tmp = "");
    void write(const std::string& path, std::shared_ptr<const void> owner, const void* p, size_t n);
    void wait_idle();
    int failures() const { return failures_; }

private:
    struct Job {
        std::string path, tmp;
        std::vector<uint8_t> data;
        std::shared_ptr<const void> owner;
        const void* p = nullptr;
        size_t n = 0;
    };
    void push(Job j);
    void run();

    std::thread th_;
    std::mutex mu_;
    std::condition_variable cv_, idle_;
    std::deque<Job> q_;
    bool quit_ = false, busy_ = false;
    int failures_ = 0;
};

void remove_tmp(const std::string& dir);

}
