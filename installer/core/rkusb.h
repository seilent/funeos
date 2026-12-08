#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "clock.h"
#include "log.h"
#include "usb.h"

namespace fd::inst {

constexpr unsigned kRkCbwMs = 2000, kRkReadyMs = 2000, kRkInfoMs = 2000, kRkReadMs = 10000, kRkWriteMs = 30000;
constexpr unsigned kRkResetMs = 2000;
constexpr uint8_t kRkIn = 0x81, kRkOut = 0x02;
constexpr uint16_t kRkPacket = 512;
constexpr uint32_t kRkSector = 512, kRkChunk = 128, kRkBase = 8192, kRkParm = 8192, kRkFloor = 0x6000;
constexpr uint64_t kRkBootMax = 33554432;
constexpr size_t kRkInfoMin = 11, kRkInfoMax = 512, kRkResidues = 5;
constexpr bool kRkResidueCheck = false;

enum class RkStatus {
    Ok, Interface, Usb, Timeout, Short, Sign, Tag, Status, Residue, Failed, Layout, NotReady, NotAllowed, Range,
    Stopped, Cut
};

const char* rk_status_name(RkStatus s);

struct RkError {
    RkStatus status = RkStatus::Ok;
    UsbError usb = UsbError::Ok;
    const char* step = "";
    bool ok() const { return status == RkStatus::Ok; }
};

std::string rk_error_text(const RkError& e);

struct RkOp {
    uint8_t code, sub, cb, flags, slot;
    const char* name;
};

struct RkPart {
    const char* name;
    uint32_t start, size;
    bool grow;
};

struct RkResidue {
    const char* op = "";
    uint64_t csws = 0, nonzero = 0;
    uint32_t low = 0, high = 0;
};

using RkSink = bool (*)(void* arg, const uint8_t* data, size_t n);

const RkPart* rk_part(const char* name);

class Rkusb {
public:
    Rkusb(Transport& t, Clock& c, Log& log) : t_(t), c_(c), log_(log) {}
    RkError open(const UsbDevice& d);
    RkError layout(std::vector<uint8_t>& parm);
    RkError read(uint64_t lba, uint64_t count, RkSink sink, void* arg);
    RkError write(const char* name, uint64_t at, const uint8_t* data, size_t n);
    RkError reset();
    void close();
    bool cut() const { return cut_; }
    bool parm() const { return parm_; }
    uint64_t emmc() const { return emmc_; }
    uint64_t end() const { return emmc_ > kRkBase ? emmc_ - kRkBase : 0; }
    const RkPart& userdata() const;
    const RkResidue* residues() const { return residues_; }

private:
    RkError fail(RkStatus s, const char* step, UsbError e = UsbError::Ok);
    RkError cut(RkStatus s, const char* step, UsbError e = UsbError::Ok);
    RkError live(const char* step);
    RkError cbw(const RkOp& op, uint32_t lba, uint16_t count, uint32_t length);
    RkError csw(const RkOp& op, uint32_t lba, unsigned timeout_ms);
    RkError data_in(const RkOp& op, void* data, size_t n, size_t least, unsigned timeout_ms);
    RkError chunk(uint32_t lba, uint16_t count, uint8_t* out);
    void csw_log(const char* step, const uint8_t* b, size_t got);
    void residue(const RkOp& op, uint32_t v, uint32_t lba);
    RkError ready();
    RkError flash_info();

    Transport& t_;
    Clock& c_;
    Log& log_;
    bool open_ = false, ready_ = false, checked_ = false, parm_ = false, cut_ = false, ended_ = false;
    uint32_t tag_ = 0;
    uint64_t emmc_ = 0;
    RkResidue residues_[kRkResidues];
};

}
