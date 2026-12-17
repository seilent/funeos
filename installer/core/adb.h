#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "adbkey.h"
#include "clock.h"
#include "log.h"
#include "usb.h"

namespace fd::inst {

constexpr uint32_t kAdbCnxn = 0x4e584e43, kAdbAuth = 0x48545541, kAdbOpen = 0x4e45504f, kAdbOkay = 0x59414b4f,
                   kAdbClse = 0x45534c43, kAdbWrte = 0x45545257;
constexpr uint32_t kAdbVersion = 0x01000001, kAdbVersionOld = 0x01000000, kAdbHostMax = 256 * 1024;
constexpr uint32_t kAuthToken = 1, kAuthSignature = 2, kAuthKey = 3;
constexpr size_t kAdbHeader = 24, kAdbPayloadMax = 1024 * 1024, kSyncDataMax = 64 * 1024, kAdbTextMax = 4096;
constexpr size_t kSumsMax = 64ull << 20;
constexpr uint64_t kAdbMsgMs = 10000, kAdbCloseMs = 1000, kAdbTextMs = 60000, kAdbFloorRate = 400000;

using Sink = std::function<bool(const uint8_t*, size_t)>;
using Source = std::function<bool(std::string&)>;
using Stop = std::function<bool()>;

constexpr uint64_t adb_rate_ms(uint64_t idle_ms, uint64_t bytes) { return idle_ms + bytes / (kAdbFloorRate / 1000); }

struct AdbMsg {
    uint32_t cmd = 0, arg0 = 0, arg1 = 0;
    std::string data;
};

uint32_t adb_sum(const std::string& data);
std::string adb_header(const AdbMsg& m);
bool adb_parse_header(const uint8_t* h, AdbMsg& m, uint32_t& len, uint32_t& sum);
std::string adb_wrap(const std::string& cmd);
bool adb_unwrap(const std::string& text, std::string& out, int& rc);

enum class AdbState { Connected, NeedAllow, Failed };

struct SyncStat {
    uint32_t mode = 0, size = 0, mtime = 0;
};

struct SyncEnt {
    std::string name;
    uint32_t mode = 0, size = 0, mtime = 0;
};

class Adb {
public:
    Adb(Transport& t, Clock& c, Log& log) : t_(t), c_(c), log_(log) {}
    UsbError open(const UsbDevice& d);
    void close();
    AdbState connect(const AdbKey* key, uint64_t timeout_ms);
    AdbState wait_allow(uint64_t timeout_ms);
    uint32_t version() const { return version_; }
    uint32_t maxdata() const { return maxdata_; }
    const std::string& banner() const { return banner_; }
    const std::string& error() const { return err_; }
    bool timed_out() const { return timed_out_; }
    bool restarted() const { return restarted_; }
    const std::string& open_step() const { return open_step_; }
    bool exec(const std::string& cmd, const Sink& sink, uint64_t idle_ms, const std::string& refused = "",
              uint64_t limit_ms = 0, const Stop& stop = nullptr);
    bool run(const std::string& cmd, std::string& out, int& rc, uint64_t idle_ms = kAdbMsgMs,
             size_t cap = kAdbTextMax, uint64_t limit_ms = kAdbTextMs, const Stop& stop = nullptr);
    bool reboot_bootloader();
    bool reboot();
    std::string root();
    std::string unroot();
    bool reboot_loader();
    bool sync_start();
    void sync_end();
    bool stat(const std::string& path, SyncStat& st);
    bool list(const std::string& path, std::vector<SyncEnt>& out, bool* full = nullptr, const Stop& stop = nullptr);
    bool recv(const std::string& path, const Sink& sink, uint64_t limit_ms = 0, const Stop& stop = nullptr);
    bool send(const std::string& path, uint32_t mode, uint32_t mtime, const Source& src);
    bool send_text(const std::string& path, uint32_t mode, uint32_t mtime, const std::string& data);

private:
    bool fail(const std::string& why);
    bool put(const AdbMsg& m);
    bool get(AdbMsg& m, uint64_t timeout_ms);
    AdbState connected(const AdbMsg& m);
    bool stream_open(const std::string& service);
    bool once(const char* service);
    std::string reply(const char* service);
    bool pump(uint64_t timeout_ms);
    bool pump_until(uint64_t end, const Stop& stop = nullptr);
    bool stream_write(const std::string& data);
    bool stream_read(std::string& out, size_t n, const Stop& stop = nullptr);
    void stream_close();
    bool sync_put(const char* id, const std::string& data);
    bool sync_head(std::string& id, uint32_t& len, const Stop& stop = nullptr);

    Transport& t_;
    Clock& c_;
    Log& log_;
    uint8_t in_ = 0, out_ = 0;
    bool open_ = false, signed_ = false, stream_ = false, closed_ = false, acked_ = false, timed_out_ = false;
    bool restarted_ = false;
    uint32_t version_ = 0, maxdata_ = 4096, local_ = 0, remote_ = 0, next_ = 1;
    std::string banner_, err_, rx_, open_step_;
};

}
