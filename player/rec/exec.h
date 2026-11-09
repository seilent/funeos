#pragma once
#include <cstdint>
#include <string>
#include <sys/types.h>
#include <vector>

namespace fd::rec {

struct Done {
    int rc = 0;
    std::string out, err;
};

class Runner {
public:
    virtual ~Runner() = default;
    virtual bool start(const std::vector<std::string>& argv, std::string& why) = 0;
    virtual bool live() const = 0;
    virtual void kill() = 0;
    virtual void reap() = 0;
    virtual bool take(Done& d) = 0;
    virtual void fds(std::vector<int>& out) const = 0;
    virtual void on_fd(int fd) = 0;
};

class ForkRunner : public Runner {
public:
    ForkRunner() = default;
    ~ForkRunner() override;
    ForkRunner(const ForkRunner&) = delete;
    ForkRunner& operator=(const ForkRunner&) = delete;
    bool start(const std::vector<std::string>& argv, std::string& why) override;
    bool live() const override { return pid_ > 0; }
    void kill() override;
    void reap() override;
    bool take(Done& d) override;
    void fds(std::vector<int>& out) const override;
    void on_fd(int fd) override;
    pid_t fork_tid() const { return fork_tid_; }

private:
    void drain(int& fd, std::string& buf);

    pid_t pid_ = -1, fork_tid_ = -1;
    int out_ = -1, err_ = -1, status_ = 0;
    bool exited_ = false;
    std::string obuf_, ebuf_;
};

}
