#pragma once
#include <string>
#include <vector>

#include "../core/input.h"
#include "state.h"

namespace fd::rec {

class Scanner {
public:
    Scanner(Input& in, const Probe& p) : in_(in), p_(p) {}
    ~Scanner();
    Scanner(const Scanner&) = delete;
    Scanner& operator=(const Scanner&) = delete;
    int scan();
    bool any() const { return keys_ + touch_ > 0; }
    int keys() const { return keys_; }
    int touch() const { return touch_; }
    void spies(std::vector<int>& out) const;
    void on_spy(int fd);
    void forget(int fd);

private:
    struct Dev {
        std::string node, name;
        int fd = -1, spy = -1;
        bool touch = false;
    };
    int io(int fd, unsigned long req, void* arg) const;

    Input& in_;
    Probe p_;
    std::vector<Dev> devs_;
    int keys_ = 0, touch_ = 0;
};

}
