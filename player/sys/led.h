#pragma once
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../board/kinds.h"
#include "ledstate.h"

namespace fd {

class Led {
public:
    ~Led();
    void open(const std::string& path, int retry_ms = 5000);
    void open(const std::string& dir, const std::string& red, const std::string& blue, const board::LedPwm* table,
              size_t n, int retry_ms = 5000);
    bool writable() const;
    void show(int id);
    void close(int last, int wait_ms = 2000);
    int written() const;
    bool settled() const;

private:
    struct Shared {
        std::string path;
        int fd = -1, retry_ms = 5000;
        bool pwm = false;
        std::string paths[3];
        int fds[3] = {-1, -1, -1};
        std::vector<board::LedPwm> table;
        int trig = -1, red = -1, blue = -1;
        std::mutex mu;
        std::condition_variable cv;
        int want = -1, written = -1;
        bool quit = false, busy = false, logged = false, ok = false;
    };
    static void run(std::shared_ptr<Shared> s);
    static bool write_pwm(Shared& s, int id, int& err, std::string& bad, bool& opened);

    std::shared_ptr<Shared> s_;
    std::thread th_;
};

}
