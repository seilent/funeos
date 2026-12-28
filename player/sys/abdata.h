#pragma once
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <fcntl.h>
#include <functional>
#include <string>
#include <sys/types.h>
#include <unistd.h>
#include <utility>
#include <vector>

#include "../board/board.h"
#include "../lib/util.h"
#include "partro.h"

namespace fd {

constexpr off_t kAbOffset = 2048;
constexpr size_t kAbSize = 32, kAbCrcSpan = 28, kBcbCommandSize = 32;
constexpr size_t kMiscSector = 512, kStatusAt = 32, kStatusSize = 32, kRecordAt = 64, kRecordSize = 448;
constexpr size_t kRecSlots = 4, kRecEntries = board::kRecNames.size(), kRecName = 16, kRecFile = 64, kRecReserved = 52;
constexpr uint8_t kAbMajor = 1, kAbMaxPriority = 15, kAbMaxTries = 7, kRecVersion = 1;
constexpr uint8_t kRecLast = (uint8_t)(kRecEntries + (board::kUpdateKind == board::UpdateKind::A105Ab ? 1 : 0));
static_assert(kRecEntries <= kRecSlots, "the board's record entries fit the record's slots");
static_assert((board::kUpdateKind != board::UpdateKind::A105Ab && board::kUpdateKind != board::UpdateKind::NwRec &&
               board::kUpdateKind != board::UpdateKind::RkRec) ||
                  board::kRecNames[0][0] != '\0',
              "a board with a record names its entries");

struct AbSlot {
    uint8_t priority = 0, tries = 0, successful = 0, verified = 0;
};

enum class AbError { Ok, Io, Magic, Version, Crc, Slot, Unbootable, Readback };
enum class AbEdit { Refill, Reset, Unbootable };
enum class BcbCommand { Clear, Recovery, Bootloader };
enum class BcbCrash { None, Crash, CrashAdb, Package, PackageAdb };
enum class SlotRole { Stock, Funeos };

enum class RecKind : uint8_t { Update = 1, Reflash = 2, Install = 3 };
enum class RecState : uint8_t { Armed = 1, Writing = 2 };
enum class RecStage : uint8_t { None = 0 };
enum class RecRead { None, Mine, Unknown };
constexpr uint8_t kRecData = 1, kRecCard = 2, kRecOlder = 4, kRecHoldDone = 1, kRecWriterHeld = 2, kRecWriterTry = 4;

constexpr RecStage rec_stage(size_t entry) { return (RecStage)(entry + 1); }
constexpr RecStage kRecReset = rec_stage(kRecEntries);
static_assert(board::kUpdateKind != board::UpdateKind::A105Ab || (uint8_t)kRecReset == kRecLast,
              "the a/b reset stage is the last stage a record holds");

struct RecEntry {
    std::string name;
    uint64_t size = 0;
    uint8_t sha[32] = {};
};

struct UpdRecord {
    uint8_t version = kRecVersion;
    RecKind kind = RecKind::Update;
    RecState state = RecState::Armed;
    RecStage stage = RecStage::None;
    uint8_t count = 0, target = 0, source = 0;
    uint64_t file_size = 0, seq = 0, floor = 0;
    uint8_t file_sha[32] = {}, boot_before[32] = {};
    RecEntry e[kRecSlots];
    std::string file;
    uint8_t reserved[kRecReserved] = {};
};

struct AbConfig {
    int own = -1;
    SlotRole other = SlotRole::Stock, self = SlotRole::Funeos;
};

constexpr const char* kAbConfig = "/etc/funeos/ab.conf";
constexpr const char* kStockTable = "/etc/funeos/stock.txt";
constexpr size_t kCopyChunk = 1048576, kCopyHead = 4096;

int misc_open(const char* path, int flags);

struct MiscIo {
    ssize_t (*read)(int fd, void* buf, size_t n, off_t at) = ::pread;
    ssize_t (*write)(int fd, const void* buf, size_t n, off_t at) = pwrite_at;
    int (*sync)(int fd) = ::fsync;
    int (*open)(const char* path, int flags) = misc_open;
    int (*ro)(int fd, int on) = part_ro;
    int direct = O_DIRECT;
};

struct StockRows {
    std::string version, vendor_md5, m4_os_md5, vbmeta_md5;
    uint64_t vendor_bytes = 0, m4_os_bytes = 0, vbmeta_bytes = 0;
    std::vector<std::pair<std::string, uint64_t>> parts;
};

struct StockCopyIo {
    MiscIo io;
    std::string sys_block = "/sys/class/block", dev_dir = "/dev";
    std::string cmdline, ab_conf, table, build_prop, model, mounts;
    volatile sig_atomic_t* stop = nullptr;
    std::function<void(const std::string&)> say;
};

const char* ab_error_name(AbError e);
const char* bcb_text(BcbCommand c);
AbError ab_check(const uint8_t* raw);
AbSlot ab_slot(const uint8_t* raw, int slot);
void ab_seal(uint8_t* raw);
AbError ab_edit(uint8_t* raw, int slot, AbEdit e);
AbError ab_read(const std::string& dev, uint8_t* raw, const MiscIo& io = {});
AbError ab_write(const std::string& dev, int slot, AbEdit e, const MiscIo& io = {});
AbError bcb_read(const std::string& dev, std::string& out, const MiscIo& io = {});
AbError bcb_write(const std::string& dev, BcbCommand c, const MiscIo& io = {});
AbError sector_read(const std::string& dev, uint8_t* sector, const MiscIo& io = {});
AbError sector_write(const std::string& dev, const uint8_t* sector, const MiscIo& io = {});
void bcb_compose(uint8_t* sector, BcbCommand c, const std::string& result = "", const UpdRecord* rec = nullptr);
std::string bcb_result(const uint8_t* sector);
void bcb_crash_compose(uint8_t* sector, BcbCrash c);
BcbCrash bcb_crash(const uint8_t* sector);
const char* bcb_crash_word(BcbCrash c);
void rec_encode(const UpdRecord& r, uint8_t* sector);
RecRead rec_decode(const uint8_t* sector, UpdRecord& out);
bool rec_magic(const uint8_t* sector);
const char* rec_stage_name(RecStage s);
int funeos_slot(const AbConfig& cfg);
bool stock_bootable(const uint8_t* raw, int slot);
bool ab_stock_next(const AbConfig& cfg, const uint8_t* raw);
std::string read_text(const std::string& path);
int slot_of(const std::string& cmdline);
bool ab_config(const std::string& text, const std::string& cmdline, AbConfig& out);
std::string emmc_part(const std::string& part, const std::string& sys_block = "/sys/class/block",
                      const std::string& dev_dir = "/dev");
std::string dumchar_part(const std::string& part, const std::string& table = "/proc/dumchar_info",
                         const std::string& sys_block = "/sys/class/block");
std::string misc_device(const std::string& sys_block = "/sys/class/block", const std::string& dev_dir = "/dev");
std::string slot_suffix(int slot);
std::string block_path(const std::string& name, const std::string& sys_block = "/sys/class/block",
                       const std::string& dev_dir = "/dev");
bool block_size(const std::string& path, uint64_t& bytes, const MiscIo& io = {});
AbError scan(int fd, uint64_t at, uint64_t bytes, const MiscIo& io,
             const std::function<bool(const uint8_t*, size_t)>& fn);
AbError block_scan(const std::string& path, uint64_t at, uint64_t bytes,
                   const std::function<bool(const uint8_t*, size_t)>& fn, const MiscIo& io = {});
AbError block_md5(const std::string& path, uint64_t at, uint64_t bytes, std::string& hex, int out = -1,
                  const MiscIo& io = {});
AbError block_dump(const std::string& path, uint64_t at, uint64_t bytes, int out, const std::string& sums,
                   const MiscIo& io = {});
std::string prop_value(const std::string& text, const std::string& key);
bool stock_rows(const std::string& table, const std::string& model, StockRows& out);
std::string stock_source(const StockCopyIo& c, int& f, std::string& model, StockRows& rows);
int stock_copy(const StockCopyIo& c);

}
