#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <sys/mount.h>
#include <vector>

#include "../lib/instwords.h"
#include "abdata.h"

namespace fd {

constexpr uint8_t kArmTriesMin = 5, kUpdBoots = 3, kInstallTries = 2;
constexpr int kInstallLowBattery = 10;
constexpr const char* kUpdDataDir = "/data/funeos/update";
constexpr const char* kUpdDataRel = "/funeos/update";
constexpr const char* kUpdModel = "/data/funeos/model";
constexpr const char* kInstallState = instwords::kInstallFile;
constexpr const char* kMenuMark = "/funeos.menu";
constexpr const char* kUpdComputer = "plug it into a computer";
constexpr const char* kUpdDone = "done";
constexpr const char* kUpdPlug = "powering off, plug in to continue";
constexpr const char* kCardCheckLine = "boot funeos to check the card";
constexpr const char* kUpdCut = "the update did not finish";
constexpr const char* kUpdKept = "/funeos.kept";

struct UpdEnv {
    std::string misc, sys_block = "/sys/class/block", dev_dir = "/dev";
    std::string ab_conf, cmdline;
    std::string data_dir = kUpdDataDir, model = kUpdModel, card_root;
    std::string run_dir = "/tmp/funeos", tmp_dir = "/tmp/funeos/update", version;
    std::string start_reg = "/sys/devices/platform/mt-pmic/pmic_access";
    uint32_t own_seq = 0, image_seq = 0;
    bool test_ok = true, recovery = false;
    int battery_min = 30;
    int64_t screen_off_ms = 300000, battery_wait_ms = 300000;
    MiscIo io;
    int (*mount)(const char* src, const char* at, const char* type, unsigned long flags, const void* data) = ::mount;
};

struct CardProof {
    std::string node, vol;
};

struct UpdWriter {
    int fd = -1;
    uint64_t at = 0, size = 0;
    uint8_t sha[32] = {};
    std::string fw;
};

enum class Early { Nothing, Cleared, Rearm, Exited, Charge };
enum class UpdEnd { Menu, Reboot, PowerOff, Stop, Install };
enum class UpdKey : uint8_t { Nothing, Cancels, PowersOff, Back };
enum class UpdExit : uint8_t { Done, NoRecord, NoAndroid, Failed };
enum class UpdCrash : uint8_t { Done, Refused, NoTries, Failed };
enum class UpdOff : uint8_t { PowerOff, Fastboot };
enum class UpdCard : uint8_t { Ready, NoCard, NoFile, Other, NotSigned, Unreadable };
enum class UpdData : uint8_t { Ok, NotMounted, Check, Failed };

struct UpdShow {
    std::string status;
    UpdKey key = UpdKey::Nothing;
    bool writes = false;
    int capacity = -1, floor = 0;
    bool unread = false;
};

class UpdScreen {
public:
    bool dark()
    {
        if (dark_)
            return false;
        dark_ = true;
        return true;
    }
    bool show(const UpdShow& s)
    {
        if (!dark_ || s.capacity >= 0)
            return false;
        dark_ = false;
        return true;
    }

private:
    bool dark_ = false;
};

struct UpdHooks {
    std::function<bool()> watchdog;
    std::function<void()> feed;
    std::function<void(const std::string&)> log;
    std::function<void()> page;
    std::function<void(const UpdShow&)> show;
    std::function<void()> screen_off;
    std::function<int()> capacity;
    std::function<bool()> charger;
    std::function<bool()> power;
    std::function<int64_t()> now_ms;
    std::function<void(int)> sleep_ms;
    std::function<uint64_t()> mem_available;
    std::function<bool(uint8_t src, std::string& root)> mount;
    std::function<void(uint8_t src)> umount;
    std::function<bool(const char* stage)> stop;
    std::function<void()> start_screen;
    std::function<int(const std::vector<std::string>& argv, int64_t ms, std::string& out, bool& cut, int& sig)> run;
};

UpdEnv upd_env();
std::string slot_part(const UpdEnv& env, const char* name, int slot);
uint64_t part_bytes(const UpdEnv& env, const std::string& dev);
bool part_sha(const std::string& dev, uint64_t n, uint8_t* sha, const std::function<void()>& tick = {},
              const MiscIo& io = {}, const std::atomic<bool>* cancel = nullptr);
std::string part_prefix(const UpdEnv& env, const std::string& part, uint64_t n, const std::function<void()>& feed,
                        std::vector<std::pair<std::string, std::string>>& seen,
                        const std::atomic<bool>* cancel = nullptr);
bool rec_stale(const UpdRecord& r, const uint8_t* boot_sha);
bool charger_boot(const std::string& cmdline);
std::string nwa_once(const UpdEnv& env, bool set);
extern const char kSonyDiffers[];
std::string nwa_sony_file(const UpdEnv& env);
int nwa_sony_open(const UpdEnv& env, uint8_t* sha, std::string& why);
std::string nwa_sony_back(const UpdEnv& env);
std::string upd_player_off(const char* tag);
bool upd_writer_put(const UpdEnv& env, const UpdWriter& writer, const std::string& dev,
                    const std::function<void()>& feed = {});
std::string upd_arm(const UpdEnv& env, RecKind kind, const std::string& file,
                    const std::function<std::string(uint32_t)>& before = {}, const UpdWriter* writer = nullptr,
                    bool older = false);
std::string upd_disarm(const UpdEnv& env);
Early upd_early(const UpdEnv& env, std::string& word, std::string& why,
                const std::function<std::string(const std::string&)>& before = {});
const char* rec_entry(const uint8_t* sector);
UpdEnd upd_run(const UpdEnv& env, const UpdHooks& h, std::string* why = nullptr);
UpdEnd upd_pick(const UpdEnv& env, const UpdHooks& h, std::string& why);
bool upd_install_read(const UpdEnv& env, UpdRecord& r);
UpdExit upd_install_exit(const UpdEnv& env, std::string& why);
void upd_kept_off(const UpdEnv& env);
std::string upd_install_off(const UpdEnv& env, UpdOff how, const std::function<void()>& feed = {});
int upd_early_rc(Early e);
int upd_exit_rc(UpdExit x);
UpdCrash upd_crash(const UpdEnv& env, BcbCrash c, std::string& why);
int upd_crash_rc(UpdCrash x);
std::string upd_hold_end(const UpdEnv& env);
void upd_install_say(const UpdEnv& env, const std::string& line);
const char* upd_card_word(UpdCard c);
std::string upd_card_seen(const UpdEnv& env, const UpdRecord& r, const std::string& at);
UpdCard upd_card_check(const UpdEnv& env, const UpdRecord& r, const std::string& at, const std::function<bool()>& go);
bool upd_mount_data(const UpdEnv& env, const std::string& at, const std::function<void()>& feed, bool noload = false);
UpdData upd_mount_data_rw(const UpdEnv& env, const std::string& at, const std::function<void()>& feed);
bool upd_data_slot(const UpdEnv& env, const std::string& at, const std::function<void()>& feed);
UpdData upd_builtin(const UpdEnv& env, const std::string& at, const UpdHooks& h, std::string& line);
bool upd_mount_card(const UpdEnv& env, const std::string& at, const std::function<void()>& feed,
                    const std::function<void(int)>& sleep_ms);
std::string upd_mount_card_rw(const UpdEnv& env, const std::string& at, const std::string& data, CardProof& proof,
                              const std::string& key = "");
bool upd_umount_card(const std::string& at, const std::string& data, CardProof& proof);
bool upd_data_ro(const UpdEnv& env, const std::string& at, bool ro);
std::string upd_card_probe(const UpdEnv& env, const std::string& data, std::string& key);
bool upd_card_android(const UpdEnv& env, const std::string& at);
std::string upd_card_sound(const UpdEnv& env, const std::string& data, std::string& key);
struct RecInstall {
    bool go = false, older = false;
    std::string version;
};
std::string upd_recovery_install(const UpdEnv& env, const std::string& at, RecInstall& i);
AbError upd_setup_gpt(const UpdEnv& env, const std::string& name, const std::string& at, int out,
                      const std::string& sums);

struct UptHeader;
struct UptEntry;
std::string rk_layout(const UpdEnv& env);
std::string rk_heads(const UpdEnv& env, const std::string& path, UptHeader& h, const std::string& text, uint64_t& seq,
                     const std::function<void()>& feed,
                     const std::vector<std::pair<std::string, std::string>>& seen = {},
                     const std::atomic<bool>* cancel = nullptr);
std::string rk_boot(const std::string& path, UptHeader& h, const std::string& text, const uint8_t* sha);
std::string rk_back(const std::string& path, UptHeader& h, const std::string& text, const std::string& fw);
std::string rk_own(const std::string& path, UptHeader& h, const std::string& text, const UpdWriter& own);
std::string rk_running(const UpdEnv& env, const std::string& path, const UptHeader& head,
                       const std::atomic<bool>* cancel = nullptr);
std::string nwa_running(const UpdEnv& env, const std::string& path, const UptHeader& head, uint64_t& seq,
                        const std::atomic<bool>* cancel = nullptr);
std::string nwa_fit(const UpdEnv& env, const std::string& path, const UptHeader& head);
std::string rk_logo(const UptHeader& h);
std::string rk_misc_rest(const UpdEnv& env, uint8_t* sector = nullptr);
std::string rk_zero_head(const UpdEnv& env);
int rk_writer(const std::string& root, uint64_t& size, uint8_t* sha, std::string* fw = nullptr);
int rk_own_writer(const UpdEnv& env, uint64_t& size, uint8_t* sha);
bool rk_writer_ok(const std::string& root);
int rk_hold(const UpdEnv& env, const std::atomic<bool>* cancel = nullptr);
std::string rk_keep(const UpdEnv& env, const std::string& seen, const std::function<bool()>& power, std::string& done);

}
