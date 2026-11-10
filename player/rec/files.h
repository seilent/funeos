#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <sched.h>
#include <string>
#include <sys/types.h>
#include <vector>

#include "../gfx/present.h"

namespace fd::rec {

class Beat {
public:
    explicit Beat(std::string dir) : dir_(std::move(dir)) {}
    bool beat();
    uint64_t count() const { return n_; }

private:
    std::string dir_;
    uint64_t n_ = 0;
};

bool write_state(const std::string& dir, const std::string& line);

class Light {
public:
    explicit Light(std::string path) : path_(std::move(path)) {}
    int write();
    bool set(int v);
    bool lit(int& now, int& actual) const;

private:
    std::string path_;
};

class MiscRead {
public:
    MiscRead();
    bool start(const std::string& path, int flags);
    bool busy() const;
    bool take(std::vector<uint8_t>& blk, ssize_t& n, int& err);
    int event_fd() const;

private:
    struct Shared;
    std::shared_ptr<Shared> s_;
};

int read_int(const std::string& path, int fallback);
int64_t dir_avail(const std::string& dir);
std::string pin_cpus(const std::string& sys, const std::function<int(const cpu_set_t&)>& set);
void child_cpus();
bool dump_frame(Presenter& p, const std::string& dir, int64_t avail);

}
