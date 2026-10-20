#pragma once
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <thread>
#include <vector>

#include "index.h"

namespace fd {

class Persist {
public:
    ~Persist();
    void start();
    void stop();
    uint64_t write(const std::string& path, std::vector<uint8_t> data, const std::string& tmp = "");
    uint64_t write(const std::string& path, std::shared_ptr<const void> owner, std::vector<Segment> segs);
    uint64_t remove(const std::string& path, const std::string& keep);
    void hold(const std::string& prefix);
    uint64_t done_below();
    std::vector<uint64_t> take_failed(const std::vector<uint64_t>& seqs);
    void gate(int jobs);

private:
    struct Job {
        std::string path, tmp, keep;
        bool unlink = false;
        std::vector<uint8_t> data;
        std::shared_ptr<const void> owner;
        std::vector<Segment> segs;
        uint64_t seq = 0;
        std::vector<uint64_t> replaced;
    };
    uint64_t push(Job j);
    void fail(const Job& j);
    void run();
    bool held(const std::string& path) const;

    std::thread th_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Job> q_;
    std::string held_, busy_;
    uint64_t next_ = 1, busy_seq_ = 0;
    std::vector<uint64_t> failed_;
    std::vector<dev_t> rofs_;
    int gate_ = -1;
    bool quit_ = false;
};

void remove_tmp(const std::string& dir);

}
