#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <thread>
#include <vector>

#include "hold.h"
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
    uint64_t call(std::function<void()> fn);
    void hold(const std::string& prefix, HoldKind kind = HoldKind::Release);
    bool held() const { return holding_.load() && ack_.load() == gen_.load(); }
    pid_t tid() const { return tid_.load(); }
    uint64_t done_below();
    std::vector<uint64_t> take_failed(const std::vector<uint64_t>& seqs);
    void gate(int jobs);

private:
    struct Job {
        std::string path, tmp, keep;
        bool unlink = false;
        std::function<void()> fn;
        std::vector<uint8_t> data;
        std::shared_ptr<const void> owner;
        std::vector<Segment> segs;
        uint64_t seq = 0;
        std::vector<uint64_t> replaced;
    };
    uint64_t push(Job j);
    void fail(const Job& j);
    void run();
    bool under(const std::string& path) const;

    std::thread th_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Job> q_;
    std::string held_, busy_;
    uint64_t next_ = 1, busy_seq_ = 0;
    std::vector<uint64_t> failed_;
    std::vector<dev_t> rofs_;
    int gate_ = -1;
    bool quit_ = false, gone_ = false;
    std::atomic<bool> holding_{false};
    std::atomic<uint32_t> gen_{0}, ack_{0};
    std::atomic<pid_t> tid_{0};
};

void remove_tmp(const std::string& dir);

}
