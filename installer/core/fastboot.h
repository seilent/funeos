#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "clock.h"
#include "log.h"
#include "usb.h"

namespace fd::inst {

constexpr unsigned kFbCommandMs = 10000, kFbChunkMs = 30000, kFbDrainMs = 100;
constexpr uint64_t kFbGetvarMs = 10000, kFbUnlockMs = 300000;
constexpr size_t kFbPacketMax = 512, kFbCommandMax = 64, kFbChunk = 1u << 20;
constexpr uint32_t kFbDownloadMax = 0x19000000;

enum class FbStatus { Okay, Fail, Data, Timeout, Bad, Usb };

struct FbReply {
    FbStatus status = FbStatus::Usb;
    std::string text;
    std::vector<std::string> info;
    uint32_t data = 0;
    UsbError usb = UsbError::Ok;
    bool ok() const { return status == FbStatus::Okay; }
};

const char* fb_status_name(FbStatus s);
std::string fb_reply_text(const FbReply& r);
int fb_ability(const FbReply& r);
bool fb_number(const std::string& text, uint64_t& out);
uint64_t fb_flash_ms(size_t n);

class Fastboot {
public:
    Fastboot(Transport& t, Clock& c, Log& log) : t_(t), c_(c), log_(log) {}
    UsbError open(const UsbDevice& d, bool busy_unlock);
    void close();
    bool busy_unlock() const { return busy_; }
    FbReply command(const std::string& cmd, uint64_t timeout_ms);
    FbReply getvar(const std::string& name);
    FbReply download(const uint8_t* data, size_t n);
    FbReply flash(const std::string& part, const uint8_t* data, size_t n);
    FbReply set_active(const std::string& slot);
    FbReply reboot();
    FbReply oem_unlock();
    FbReply flashing_lock();
    FbReply unlock_ability();
    int drain();

private:
    FbReply reply(uint64_t timeout_ms);

    Transport& t_;
    Clock& c_;
    Log& log_;
    uint8_t iface_ = 0, in_ = 0, out_ = 0;
    bool busy_ = false, open_ = false;
};

}
