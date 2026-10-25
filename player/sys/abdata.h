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
constexpr uint8_t kAbMajor = 1, kAbMaxPriority = 15, kAbMaxTries = 7;

struct AbSlot {
    uint8_t priority = 0, tries = 0, successful = 0, verified = 0;
};

enum class AbError { Ok, Io, Magic, Version, Crc, Slot, Unbootable, Readback };
enum class AbEdit { Refill, Reset, Unbootable };
enum class BcbCommand { Clear, Recovery, Bootloader };
enum class SlotRole { Stock, Funeos };

struct AbConfig {
    int own = -1;
    SlotRole other = SlotRole::Stock, self = SlotRole::Funeos;
};

constexpr const char* kAbConfig = "/etc/funeos/ab.conf";

struct MiscIo {
    ssize_t (*read)(int fd, void* buf, size_t n, off_t at) = ::pread;
    ssize_t (*write)(int fd, const void* buf, size_t n, off_t at) = ::pwrite;
    int (*sync)(int fd) = ::fsync;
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
std::string read_text(const std::string& path);
int slot_of(const std::string& cmdline);
bool ab_config(const std::string& text, const std::string& cmdline, AbConfig& out);
std::string emmc_part(const std::string& part, const std::string& sys_block = "/sys/class/block",
                      const std::string& dev_dir = "/dev");
std::string misc_device(const std::string& sys_block = "/sys/class/block", const std::string& dev_dir = "/dev");

}
