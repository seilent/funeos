#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <thread>
#include <vector>

namespace fd {

struct UacInfo {
    int format = 0, rate = 0, bits = 0;
};

class UacDev {
public:
    virtual ~UacDev() {}
    virtual bool open() = 0;
    virtual void close() = 0;
    virtual int prepare(int& ready) = 0;
    virtual int info(UacInfo& out) = 0;
    virtual ssize_t read(void* buf, size_t n) = 0;
};

class RealUacDev : public UacDev {
public:
    explicit RealUacDev(const std::string& path) : path_(path) {}
    ~RealUacDev() override { close(); }
    bool open() override;
    void close() override;
    int prepare(int& ready) override;
    int info(UacInfo& out) override;
    ssize_t read(void* buf, size_t n) override;

private:
    std::string path_;
    int fd_ = -1;
};

struct UacEvent {
    enum Type { Start, End } type;
    int fd = -1;
    uint32_t rate = 0;
    int bits = 0;
};

bool uac_dop(const int32_t* s, size_t frames);
int uac_pipe_bytes(int rate);

class UacRelay {
public:
    explicit UacRelay(UacDev& dev) : dev_(dev) {}
    ~UacRelay();
    bool start();
    void stop();
    bool running() const { return th_.joinable(); }
    int event_fd() const { return efd_; }
    bool take(UacEvent& e);
    void set_host(bool configured) { host_ = configured; }
    uint32_t streams() const { return streams_.load(); }
    uint32_t frames() const { return frames_.load(); }
    uint32_t muted() const { return muted_.load(); }
    bool dop_now() const { return dop_now_.load(); }

private:
    void run();
    void post(const UacEvent& e);
    int pass(int fd, const uint8_t* buf, size_t n);
    bool nap(int ms);
    void discard(std::vector<int32_t>& buf, size_t chunk);

    UacDev& dev_;
    std::thread th_;
    std::atomic<bool> quit_{false}, host_{true}, dop_now_{false};
    std::mutex mu_;
    std::deque<UacEvent> ev_;
    int efd_ = -1, wake_ = -1;
    std::atomic<uint32_t> streams_{0}, muted_{0}, frames_{0};
};

}
