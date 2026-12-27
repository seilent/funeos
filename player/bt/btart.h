#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <time.h>
#include <vector>

#include "../gfx/canvas.h"
#include "bip.h"
#include "l2cap.h"

namespace fd {

struct BtArtTarget {
    std::string address, handle, track;
    uint16_t psm = 0;

    bool empty() const { return address.empty() || !psm; }
    bool operator==(const BtArtTarget& o) const
    {
        return address == o.address && handle == o.handle && psm == o.psm && track == o.track;
    }
    bool operator!=(const BtArtTarget& o) const { return !(*this == o); }
};

struct BtArtEvent {
    enum Type { Opened, Art, Closed, GaveUp } type = Opened;
    uint32_t serial = 0;
    std::string address, handle;
    bool ok = false;
    Image np, np_row, saver;
    std::vector<uint8_t> jpg;
    uint32_t crc = 0;
    int w = 0, h = 0;
};

class BtArtPort {
public:
    virtual ~BtArtPort() {}
    virtual bool acl(const std::string& address) = 0;
    virtual int connect(const std::string& address, uint16_t psm, L2capInfo& info, int stop) = 0;
    virtual uint16_t obex_psm(const std::string& address, std::string& why, int stop) = 0;
    virtual void close(int fd) = 0;
};

struct BtArtOptions {
    std::shared_ptr<BtArtPort> port;
    BipTimes times;
    int retry_ms[3] = {2000, 5000, 15000};
    int acl_ms = 1000;
    int steady_ms = 30000;
    int rearm_ms = 30000;
    int close_ms = 1000;
    int stop_ms = 500;
    std::function<int64_t()> clock;
};

bool bt_timer(timer_t& t);
bool bt_bounded(timer_t t, int ms, const std::function<void()>& f);
bool bt_jpeg_size(const uint8_t* d, size_t n, int& w, int& h);

class BtArt {
public:
    explicit BtArt(const BtArtOptions& o = BtArtOptions());
    ~BtArt() { stop(); }
    bool start();
    void stop();
    bool up() const { return th_.joinable(); }
    int event_fd() const;
    void want(const BtArtTarget& t);
    bool take(BtArtEvent& e);

    struct State;

private:
    std::shared_ptr<State> s_;
    std::thread th_;
};

}
