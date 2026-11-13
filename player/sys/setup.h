#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "abdata.h"
#include "gpt.h"

namespace fd {

enum class SetupAction : uint8_t { Offer, OfferAgain, Format, Normal, FinishRestore, Restored, Error };
enum class SetupRun : uint8_t { Player, Setup, Format, Choice, Restore, Error };

struct DiskCheck {
    SetupAction action = SetupAction::Error;
    std::string why;
    bool repair_primary = false, repair_backup = false, pending = false;
    Sectors lba0;
    GptCopy primary, backup;
    SetupRecord rec;
    std::vector<SizeChoice> sizes;
    int pick = 0;
};

struct SetupPlan {
    SetupRun run = SetupRun::Player;
    bool mark_done = false;
};

struct RestoreIo {
    std::string setup_dir;
    std::function<bool()> stock_slot, fastboot;
};

struct HoldRead {
    bool end = false, skip = false;
    std::string value = "waiting";
};

struct FormatIo {
    std::string mke2fs = "/sbin/mke2fs", dev, mnt;
    std::function<int(const std::vector<std::string>&)> run;
    std::function<bool(const std::string& dev, const std::string& mnt)> mount;
    std::function<bool(const std::string& mnt)> umount;
};

class EmmcDev : public BlockDev {
public:
    explicit EmmcDev(const std::string& path);
    ~EmmcDev() override;
    EmmcDev(const EmmcDev&) = delete;
    EmmcDev& operator=(const EmmcDev&) = delete;
    bool ok() const { return fd_ >= 0 && n_ > 0; }
    uint64_t sectors() const override { return n_; }
    bool read(uint64_t lba, void* buf, uint32_t n) override;
    bool write(uint64_t lba, const void* buf, uint32_t n) override;
    bool flush() override;
    bool ext_csd(uint8_t* out) override;

private:
    int fd_ = -1;
    uint64_t n_ = 0;
};

constexpr const char* kDataMarker = ".funeos-data";
constexpr const char* kSetupFiles[] = {"gpt-primary-34.img", "gpt-backup-33.img", "record.img"};

const char* setup_action_name(SetupAction a);
DiskCheck setup_check(BlockDev& d, bool full);
SetupPlan setup_plan(const DiskCheck& k, const std::string& mode, bool restore);
std::string setup_split(BlockDev& d, const DiskCheck& k, const Split& s, const std::string& mark = "");
std::string setup_repair(BlockDev& d, DiskCheck& k);
std::string setup_done(BlockDev& d, DiskCheck& k);
std::string setup_format(BlockDev& d, DiskCheck& k, const FormatIo& io);
std::string setup_restore(BlockDev& d, const DiskCheck& k, const RestoreIo& io);
std::vector<std::string> mke2fs_args(const FormatIo& io, uint64_t first, uint64_t last);
std::string size_word(const SizeChoice& c);
std::string size_item(const SizeChoice& c);
std::string guid_text(const uint8_t* g);
std::string disk_guid(const DiskCheck& k);
bool fresh_guid(uint8_t* g);
FormatIo format_io(const std::string& dev, const std::string& mnt);
std::vector<std::pair<std::string, std::vector<uint8_t>>> setup_files(const std::string& dir);
HoldRead hold_read(const std::string& text);
bool stock_slot_active(const std::string& misc, const std::string& ab_conf, const std::string& cmdline,
                       const MiscIo& io = {});
std::string hold_status(SetupState s);
bool restore_to_fastboot(bool restore, const std::string& end, const std::string& boot_id, int64_t now);
std::string stop_copy(const std::string& pid_file, int term_ms = 10000, int kill_ms = 10000);

}
