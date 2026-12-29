#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fd {

constexpr int64_t kBtMgmtWaitMs = 2000;

struct BtMgmtKey {
    std::string address;
    bool stored = false, failed = false, down = false;
    int type = -1;
};

std::vector<uint8_t> bt_mgmt_fast(bool on);
int bt_mgmt_status(const uint8_t* p, size_t n);
bool bt_mgmt_key(const uint8_t* p, size_t n, std::string& address, bool& stored, int& type);
bool bt_mgmt_failed(const uint8_t* p, size_t n, std::string& address);
bool bt_mgmt_down(const uint8_t* p, size_t n, std::string& address);

class BtMgmt {
public:
    ~BtMgmt() { close(); }
    bool open();
    void adopt(int fd) { fd_ = fd; }
    void close();
    int fd() const { return fd_; }
    void want(bool on, int64_t now);
    void read(int64_t now, std::vector<BtMgmtKey>& keys);
    bool waiting() const { return waiting_; }

private:
    void send(int64_t now);

    int fd_ = -1;
    int want_ = -1, sent_ = -1, confirmed_ = -1, failed_ = 0;
    int64_t sent_at_ = 0;
    bool waiting_ = false, retried_ = false;
};

}
