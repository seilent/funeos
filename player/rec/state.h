#pragma once
#include <cstddef>
#include <cstdint>
#include <fcntl.h>
#include <functional>
#include <string>
#include <sys/types.h>
#include <vector>

#include "../board/board.h"

namespace fd::rec {

struct Spawn;

constexpr size_t kMiscRead = 4096, kShowLogMax = 64;
constexpr const char* kPresentMode = "direct";
constexpr int kExitReboot = 10, kExitOff = 11, kExitNoPresenter = 13, kExitUsage = 2, kExitFail = 1;

struct Probe {
    uid_t owner = 0;
    bool want_block = true;
    std::string bb = board::kRecBusybox;
    std::string sys = "/sys";
    std::string bootconfig = "/proc/bootconfig";
    std::string input = "/dev/input";
    std::string backlight = board::kernel().backlight;
    std::string locks = "/proc/locks";
    std::string uptime = "/proc/uptime";
    std::string usb = board::kUsbOnline;
    int misc_flags = O_RDONLY | O_DIRECT | O_CLOEXEC;
    int (*open_excl)(const char* path) = nullptr;
    int (*input_io)(int fd, unsigned long req, void* arg) = nullptr;
    int (*uevent_open)() = nullptr;
    ssize_t (*uevent_recv)(int fd, void* b, size_t n) = nullptr;
    pid_t (*fork_engine)(const Spawn& s, std::string& why) = nullptr;
    int64_t (*avail)(const std::string& dir) = nullptr;
};

struct Env {
    bool park = false;
    std::string line, abctl, misc, userdata, card, super, entry, run, fonts, fastboot, pick, dir, ret;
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

enum class Pivot : uint8_t { Boot, Install, Android, Tools };
enum class Row : uint8_t { Blockie, Android, Wipe, PowerOff, Mount, UsbStorage, EraseCard };

struct MountLine {
    std::string node, state, modes, name;
};

struct RecState {
    bool known = false;
    std::string root, root_version, card, card_cid, install, stage, stage_n, p4, mtp, journal, bwrite, bwrite_settle,
        bwrite_gate;
    uint64_t card_bytes = 0, p4_free = 0;
    struct Update {
        std::string version, file;
    };
    struct Deploy {
        std::string id, version;
        bool is_default = false;
    };
    struct Set {
        std::string set, stamp, dir;
        uint64_t bytes = 0;
        bool offered = false;
    };
    std::vector<Update> updates;
    std::vector<Deploy> deploys;
    std::vector<Set> sets;
    std::vector<std::string> flashes;
    std::vector<MountLine> mounts;
};

struct Tools {
    bool state = false, mount = false, usb = false, install = false, mark = false;
};

struct View {
    bool park = false;
    std::string park_line;
    char slot = 0;
    bool table_known = false;
    Table table;
    Bcb bcb;
    bool abctl = false, misc = false, wipe = false, keys_return = false;
    RecState rs;
    Tools tools;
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

RecState parse_rec_state(const std::string& out, int rc, bool timed_out, std::vector<std::string>& log);
std::string shown_name(const std::string& s);
std::string count_word(uint64_t done, uint64_t total);
bool on_card(const RecState& rs, const std::string& node);
bool card_mounted(const RecState& rs);

const char* row_id(Row r);
const char* row_title(Row r);
Pivot row_pivot(Row r);
const char* pivot_name(Pivot p);
bool row_named(const std::string& id, Row& r);
bool pivot_named(const std::string& name, Pivot& p);
std::string engine_title(const std::string& id);
std::string engine_page(const std::string& id);
std::string step_word(const std::string& token);

struct Item {
    Row row = Row::PowerOff;
    Pivot pivot = Pivot::Boot;
    std::string title, value;
    std::vector<std::string> asks, lead, choices;
    int confirm = -1;
    std::string confirm_ask, key;
};

struct Rows {
    std::vector<Row> ids;
    std::vector<Item> page;
    int focus = 0;
};

Rows make_rows(const View& v);
std::vector<Item> mount_items(const RecState& s);
bool wipe_shown(const View& v);
bool android_shown(const View& v);
bool blockie_shown(const View& v);

}
