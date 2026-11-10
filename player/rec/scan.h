#pragma once
#include <string>
#include <vector>

#include "../core/input.h"
#include "state.h"

namespace fd::rec {

constexpr const char* kHomeDev = "odm:gpio_keys";
constexpr int kHomeCode = 0x2f1;

class Scanner {
public:
    Scanner(Input& in, const Probe& p, bool log_touch = false) : in_(in), p_(p), log_touch_(log_touch) {}
    ~Scanner();
    Scanner(const Scanner&) = delete;
    Scanner& operator=(const Scanner&) = delete;
    int scan();
    bool any() const { return keys_ + touch_ > 0; }
    int keys() const { return keys_; }
    int touch() const { return touch_; }
    void spies(std::vector<int>& out) const;
    void on_spy(int fd);
    void homes(std::vector<int>& out) const;
    bool on_home(int fd, std::vector<int64_t>& taps);
    void forget(int fd);

private:
    struct Dev {
        std::string node, name;
        int fd = -1, spy = -1;
        bool touch = false, seen = false, home = false, down = false;
        int frames = 0, slot = 0, id = -1, x = 0, y = 0, btn = 0;
        int64_t at = -1;
    };
    int io(int fd, unsigned long req, void* arg) const;

    Input& in_;
    Probe p_;
    bool log_touch_;
    std::vector<Dev> devs_;
    int keys_ = 0, touch_ = 0;
};

}
