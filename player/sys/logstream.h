#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

#include "../core/monocond.h"

namespace fd {

struct LogZip;

class LogStream {
public:
    enum class Pull { Wait, Piece, Last, Failed };

    ~LogStream();
    static bool offered();
    bool start();
    void cancel();
    void stop();
    void settle(const std::atomic<bool>& give_up);
    bool live() const;
    bool busy() const;
    Pull pull(size_t max, std::string& out);

private:
    void run();
    bool feed(int fd, LogZip& zip, std::string& why);
    bool put(const std::string& s, bool last = false);
    bool over() const;
    std::thread th_;
    std::atomic<bool> cancel_{false};
    mutable std::mutex mu_;
    MonoCond cv_;
    std::string buf_;
    bool live_ = false, last_ = false, failed_ = false, busy_ = false;
    int64_t end_at_ = 0, pulled_at_ = 0;
};

}
