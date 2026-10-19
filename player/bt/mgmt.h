#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace fd {

constexpr int64_t kBtMgmtWaitMs = 2000;

std::vector<uint8_t> bt_mgmt_fast(bool on);
int bt_mgmt_status(const uint8_t* p, size_t n);

class BtMgmt {
public:
    ~BtMgmt() { close(); }
    bool open();
    void adopt(int fd) { fd_ = fd; }
    void close();
    int fd() const { return fd_; }
    void want(bool on, int64_t now);
    void read(int64_t now);
    bool waiting() const { return waiting_; }

private:
    void send(int64_t now);

    int fd_ = -1;
    int want_ = -1, sent_ = -1, confirmed_ = -1;
    int64_t sent_at_ = 0;
    bool waiting_ = false, retried_ = false, logged_ = false;
};

}
