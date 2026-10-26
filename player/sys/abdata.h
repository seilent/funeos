#pragma once
#include <cstddef>
#include <cstdint>
#include <fcntl.h>
#include <string>
#include <sys/types.h>
#include <unistd.h>

namespace fd {

constexpr off_t kAbOffset = 2048;
constexpr size_t kAbSize = 32, kAbCrcSpan = 28, kBcbCommandSize = 32;
constexpr size_t kMiscSector = 512, kStatusAt = 32, kStatusSize = 32, kRecordAt = 64, kRecordSize = 448;
constexpr size_t kRecEntries = 4, kRecName = 16, kRecFile = 64, kRecReserved = 52;
constexpr uint8_t kAbMajor = 1, kAbMaxPriority = 15, kAbMaxTries = 7, kRecVersion = 1;

struct AbSlot {
    uint8_t priority = 0, tries = 0, successful = 0, verified = 0;
};

enum class AbError { Ok, Io, Magic, Version, Crc, Slot, Unbootable, Readback };
enum class AbEdit { Refill, Reset, Unbootable };
enum class BcbCommand { Clear, Recovery, Bootloader };
enum class SlotRole { Stock, Funeos };

enum class RecKind : uint8_t { Update = 1, Reflash = 2 };
enum class RecState : uint8_t { Armed = 1, Writing = 2 };
enum class RecStage : uint8_t { None = 0, System = 1, Dtbo = 2, Vbmeta = 3, Boot = 4, Reset = 5 };
enum class RecRead { None, Mine, Unknown };
constexpr uint8_t kRecData = 1, kRecCard = 2;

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
    RecEntry e[kRecEntries];
    std::string file;
    uint8_t reserved[kRecReserved] = {};
};

struct AbConfig {
    int own = -1;
    SlotRole other = SlotRole::Stock, self = SlotRole::Funeos;
};

constexpr const char* kAbConfig = "/etc/funeos/ab.conf";

int misc_open(const char* path, int flags);

struct MiscIo {
    ssize_t (*read)(int fd, void* buf, size_t n, off_t at) = ::pread;
    ssize_t (*write)(int fd, const void* buf, size_t n, off_t at) = ::pwrite;
    int (*sync)(int fd) = ::fsync;
    int (*open)(const char* path, int flags) = misc_open;
    int direct = O_DIRECT;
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
void rec_encode(const UpdRecord& r, uint8_t* sector);
RecRead rec_decode(const uint8_t* sector, UpdRecord& out);
int funeos_slot(const AbConfig& cfg);
bool stock_bootable(const uint8_t* raw, int slot);
std::string read_text(const std::string& path);
int slot_of(const std::string& cmdline);
bool ab_config(const std::string& text, const std::string& cmdline, AbConfig& out);
std::string emmc_part(const std::string& part, const std::string& sys_block = "/sys/class/block",
                      const std::string& dev_dir = "/dev");
std::string misc_device(const std::string& sys_block = "/sys/class/block", const std::string& dev_dir = "/dev");

}
