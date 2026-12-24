#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "clock.h"
#include "log.h"
#include "usb.h"

namespace fd::inst {

constexpr unsigned kMtkControlMs = 1000, kMtkHandshakeMs = 500, kMtkFlushMs = 50, kMtkRetryMs = 10;
constexpr unsigned kMtkCmdMs = 2000, kMtkStageMs = 5000, kMtkReadMs = 10000, kMtkWriteMs = 30000;
constexpr unsigned kMtkConfigWaitMs = 350, kMtkStageWaitMs = 500;
constexpr int kMtkHandshakeTries = 5;
constexpr size_t kMtkInPacket = 512;
constexpr uint32_t kMtkReadPacket = 0x100000, kMtkWritePacket = 0x100000, kMtkStagePacket = 0x1000;
constexpr uint32_t kMtkHwCode = 0x8590, kMtkHwVersionFloor = 0xca00;
constexpr uint32_t kMtkWatchdogReg = 0x10007000, kMtkWatchdogVal = 0x22000064;
constexpr uint64_t kMtkPartBase = 0x2180000, kMtkContentsMax = 14712832, kMtkMiscMax = 2048;
constexpr uint8_t kMtkUserPart = 0x8, kMtkWriteStorage = 0x1, kMtkReadStorage = 0x2;

enum class MtkStatus {
    Ok, Handshake, Echo, Status, Checksum, Sync, Chip, Short, Ack, WriteAck, Dram, Transfer, Timeout, Usb, NotAllowed,
    Range, NotReady, NoDa, Cut
};

const char* mtk_status_name(MtkStatus s);

struct MtkError {
    MtkStatus status = MtkStatus::Ok;
    UsbError usb = UsbError::Ok;
    std::string step;
    uint64_t sent = 0, size = 0;
    bool ok() const { return status == MtkStatus::Ok; }
};

std::string mtk_error_text(const MtkError& e);

struct MtkChip {
    uint32_t hw_code = 0, hw_version = 0, sw_version = 0, hw_sub_code = 0, target_config = 0;
    uint8_t bl_version = 0, brom_version = 0;
    bool secure_boot = false;
};

struct MtkEmmc {
    uint32_t status = 0;
    uint64_t ua_size = 0;
    uint8_t cid[16] = {};
    uint8_t fw_version[8] = {};
    uint8_t result_ids[16] = {};
};

struct MtkTarget {
    std::string name;
    uint64_t start = 0, size = 0;
};

struct MtkAllowlist {
    std::vector<MtkTarget> targets;
    const MtkTarget* find(const std::string& name) const;
};

using MtkSink = std::function<bool(const uint8_t* data, size_t n)>;

class Mtk {
public:
    Mtk(Transport& t, Clock& c, Log& log) : t_(t), c_(c), log_(log) {}
    MtkError open(const UsbDevice& d);
    MtkError load_da();
    MtkError read(uint64_t addr, uint64_t length, const MtkSink& sink);
    MtkError write(const MtkAllowlist& allow, const std::string& name, const uint8_t* data, size_t n);
    MtkError finish(uint32_t mode = 0);
    void close();
    bool loaded() const { return loaded_; }
    const MtkChip& chip() const { return chip_; }
    const MtkEmmc& emmc() const { return emmc_; }
    const std::vector<uint8_t>& meid() const { return meid_; }
    uint8_t speed() const { return speed_; }
    const std::string& id() const { return id_; }

private:
    MtkError fail(MtkStatus s, const char* step, UsbError e = UsbError::Ok);
    MtkError send(const void* data, size_t n, unsigned timeout_ms, const char* step);
    MtkError recv(void* data, size_t n, unsigned timeout_ms, const char* step);
    MtkError echo(const void* data, size_t n, unsigned timeout_ms, const char* step);
    MtkError echo_u32(uint32_t v, const char* step);
    MtkError recv_u16(uint16_t& v, unsigned timeout_ms, const char* step);
    MtkError recv_u32(uint32_t& v, unsigned timeout_ms, const char* step);
    MtkError expect(uint8_t want, MtkStatus miss, unsigned timeout_ms, const char* step);
    MtkError keep(MtkError e, uint64_t sent, uint64_t size);
    MtkError write_answer(uint8_t want, unsigned timeout_ms, const char* step, uint64_t sent, uint64_t size);
    MtkError da_ready(const char* step);

    MtkError handshake(uint16_t pid);
    MtkError chip_reads();
    MtkError watchdog_off();
    MtkError read_versions();
    MtkError read_meid();
    MtkError send_da(uint32_t addr, uint32_t sig_len, const uint8_t* data, size_t n);
    MtkError jump_da(uint32_t addr);
    MtkError da_results();
    MtkError stage2_config();
    MtkError stage2_send(uint32_t addr, const uint8_t* data, size_t n);
    MtkError flash_reports();
    MtkError usb_check_status();
    MtkError switch_part(uint8_t part, const char* write_step = nullptr, uint64_t size = 0);

    Transport& t_;
    Clock& c_;
    Log& log_;
    bool open_ = false, ready_ = false, loaded_ = false, cut_ = false;
    uint8_t in_ = 0, out_ = 0;
    uint8_t buf_[kMtkInPacket] = {};
    size_t buf_at_ = 0, buf_len_ = 0;
    uint32_t ins_ = 0;
    std::string id_;
    MtkChip chip_;
    MtkEmmc emmc_;
    std::vector<uint8_t> meid_;
    uint8_t speed_ = 0;
};

}
