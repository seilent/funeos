#pragma once
#include <cstddef>
#include <cstdint>
#include <fcntl.h>
#include <functional>
#include <string>
#include <sys/types.h>
#include <vector>

#include "../board/board.h"
#include "../ui/recoverypage.h"

namespace fd::rec {

constexpr size_t kMiscRead = 4096, kShowLogMax = 64;
constexpr int kExitReboot = 10, kExitOff = 11, kExitNoPresenter = 13, kExitUsage = 2, kExitFail = 1;

struct Probe {
    uid_t owner = 0;
    bool want_block = true;
    std::string bb = board::kRecBusybox;
    std::string sys = "/sys";
    std::string bootconfig = "/proc/bootconfig";
    std::string input = "/dev/input";
    std::string backlight = board::kBacklight;
    int misc_flags = O_RDONLY | O_DIRECT | O_CLOEXEC;
    int (*open_excl)(const char* path) = nullptr;
    int (*input_io)(int fd, unsigned long req, void* arg) = nullptr;
};

struct Env {
    bool park = false;
    std::string line, abctl, misc, userdata, card, super, entry, run, fonts, fastboot, pick, dir;
    bool abctl_ok = false, misc_ok = false, userdata_ok = false, bb_ok = false;
    std::vector<std::string> log;
};

struct Slot {
    int priority = 0, tries = 0, successful = 0, verity = 0;
    bool bootable = false;
};

struct Table {
    bool valid = false, bproof = false;
    Slot a, b;
    int merge = 0, refresh = -1;
    std::string cls = "invalid";
    std::vector<std::string> log;
};

enum class BcbKind : uint8_t { Zero, Ours, Foreign, Unread };
enum class Ask : uint8_t { None, Wipe, Fastboot, Sideload, Update };

struct Bcb {
    BcbKind kind = BcbKind::Unread;
    std::string reason;
    Ask ask = Ask::None;
};

enum class Row : uint8_t { Blockie, Android, Wipe, PowerOff };

struct View {
    bool park = false;
    std::string park_line;
    char slot = 0;
    bool table_known = false;
    Table table;
    Bcb bcb;
    bool abctl = false, misc = false, wipe = false;
};

using Getenv = std::function<const char*(const char*)>;

std::string slurp(const std::string& path, size_t cap = 65536);
bool exec_ok(const std::string& path, uid_t owner, std::string& why);
bool block_ok(const std::string& path, bool want_block, std::string& why);
Env read_env(const Getenv& get, const Probe& p);
char boot_slot(const std::string& bootconfig);
Table parse_show(const std::string& out, int rc, bool timed_out);
Bcb parse_bcb(const uint8_t* blk, size_t n);
std::string printable(const std::string& s, size_t cap);
std::string slot_line(const View& v);
bool wipe_disk_ok(const std::string& userdata, const Probe& p, std::string& why);
bool holders_empty(const std::string& userdata, const Probe& p);
bool hold_b(const Table& t);
bool tries_refresh(const View& v);

const char* row_id(Row r);
const char* row_title(Row r);
RecoveryPage::Act row_act(Row r);
bool row_of(RecoveryPage::Act a, Row& r);
bool row_named(const std::string& id, Row& r);

struct Rows {
    std::vector<Row> ids;
    std::vector<RecoveryPage::Row> page;
    int focus = 0;
};

Rows make_rows(const View& v);
bool wipe_shown(const View& v);

}
