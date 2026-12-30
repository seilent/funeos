#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "clock.h"
#include "log.h"
#include "usb.h"

namespace fd::inst {

constexpr unsigned kFbCommandMs = 10000, kFbChunkMs = 30000, kFbDrainMs = 100, kFbFlushMs = 3000, kFbFlushReadMs = 50;
constexpr uint64_t kFbGetvarMs = 10000, kFbUnlockMs = 300000, kFbEraseMs = 300000;
constexpr size_t kFbPacketMax = 512, kFbCommandMax = 64, kFbChunk = 1u << 20;

enum class FbStatus { Okay, Fail, Data, Timeout, OutTimeout, Bad, Usb };
enum class FbProbe { Ours, Other, Silent, Desync };

struct FbLoader {
    const char* board;
    const char* download_max;
    bool serial_probe, at_least, stay_awake;
};

extern const FbLoader kFbA105, kFbM500;

struct FbReply {
    FbStatus status = FbStatus::Usb;
    std::string text;
    std::vector<std::string> info;
    uint32_t data = 0;
    UsbError usb = UsbError::Ok;
    bool after_data = false;
    bool ok() const { return status == FbStatus::Okay; }
};

struct FbFault {
    FbStatus status = FbStatus::Okay;
    UsbError usb = UsbError::Ok;
    std::string cmd;
    uint64_t wait_ms = 0;
    size_t sent = 0, size = 0;
};

const char* fb_status_name(FbStatus s);
std::string fb_reply_text(const FbReply& r);
std::string fb_what(const std::string& cmd, const std::string& part);
int fb_ability(const FbReply& r);
bool fb_number(const std::string& text, uint64_t& out);
uint64_t fb_flash_ms(size_t n);

class Fastboot {
public:
    Fastboot(Transport& t, Clock& c, Log& log) : t_(t), c_(c), log_(log) {}
    UsbError open(const UsbDevice& d, bool busy_unlock, const std::string& want_serial = "",
                  const FbLoader& loader = kFbA105, uint64_t flush_max = 0);
    void close();
    bool busy_unlock() const { return busy_; }
    uint64_t download_cap() const { return max_; }
    bool tainted() const { return busy_ ? tainted_ : fault_.status != FbStatus::Okay; }
    const FbFault& fault() const { return fault_; }
    FbProbe probe() const { return probe_; }
    bool probe_clean() const { return clean_; }
    const std::string& probe_text() const { return probe_text_; }
    const std::string& open_step() const { return open_step_; }
    const std::string& serial() const { return serial_; }
    const std::string& id() const { return id_; }
    FbProbe identify(const std::string& want);
    FbReply command(const std::string& cmd, uint64_t timeout_ms);
    FbReply getvar(const std::string& name);
    FbReply download(const uint8_t* data, size_t n);
    FbReply flash(const std::string& part, const uint8_t* data, size_t n);
    FbReply set_active(const std::string& slot);
    FbReply erase(const std::string& part);
    FbReply reboot();
    FbReply oem_unlock();
    FbReply flashing_lock();
    FbReply unlock_ability();
    int drain();
    bool flush();

private:
    FbReply transfer(const uint8_t* data, size_t n);
    FbReply reply(uint64_t timeout_ms);
    FbReply send(const std::string& cmd, uint64_t timeout_ms);
    FbProbe check(const UsbDevice& d, const std::string& want, UsbError& e);
    void keep(const FbReply& r, const std::string& cmd, uint64_t wait_ms, size_t sent = 0, size_t size = 0);

    Transport& t_;
    Clock& c_;
    Log& log_;
    uint8_t in_ = 0, out_ = 0;
    std::string id_, serial_, probe_text_, open_step_;
    const FbLoader* loader_ = &kFbA105;
    uint64_t max_ = 0, flush_ = 0;
    FbProbe probe_ = FbProbe::Silent;
    FbFault fault_;
    bool busy_ = false, open_ = false, tainted_ = false, probed_ = false, clean_ = false;
};

}
