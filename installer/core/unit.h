#pragma once
#include <string>
#include <string_view>
#include <vector>

#include "adbkey.h"
#include "clock.h"
#include "log.h"
#include "release.h"
#include "stock.h"
#include "usb.h"

namespace fd::inst {

constexpr uint16_t kSonyVid = 0x054c, kGoogleVid = 0x18d1, kUbootVid = 0x0525, kUbootPid = 0xa4a5;
constexpr uint16_t kRecoveryPid = 0x4ee7, kFuneosPid = 0xd002, kFuneosMtpPid = 0x4ee2, kFuneosWebPid = 0x4eec;
constexpr uint16_t kA105Bcd = 0x101;
constexpr uint16_t kAudioVid = 0x22e1, kAudioPid = 0xf008;
constexpr const char* kA105Product = "fune a105";
constexpr uint16_t kStockMtpPid = 0x0cf3, kStockAdbPid = 0x0d00;
constexpr uint16_t kStockAdbPids[] = {0x0cf2, 0x0cf6, kStockAdbPid};
constexpr uint16_t kMtkVid = 0x0e8d, kMtkPid = 0x2000, kA30Bcd = 0x102, kA40Bcd = 0x105, kA50Bcd = 0x104;
constexpr uint16_t kA30SonyPid = 0x0bbf, kA40SonyPid = 0x0c71, kA50SonyPid = 0x0ca0;
constexpr uint16_t kA30SonyPids[] = {kA30SonyPid, 0x0b8b, 0x0b8d};
constexpr uint16_t kA345AudioPid = 0x0b8c;
constexpr uint16_t kRockVid = 0x2207, kRockLoaderPid = 0x330a, kDX160Bcd = 0x103;
constexpr uint16_t kDX160AdbPids[] = {0x0006, 0x0011, 0x0012, 0x0013, 0x0014};
constexpr uint16_t kDX160MtpPids[] = {0x0001, 0x0002, 0x0003, 0x0004};
constexpr uint64_t kStatusAllowMs = 10000;
constexpr size_t kCidLen = 16, kUuidLen = 16;
constexpr const char* kA30Prefix = "a30-";
constexpr const char* kA345Prefix = "a345-";
constexpr const char* kDX160Prefix = "dx160-";
constexpr const char* kM500Prefix = "m500-";
constexpr const char *kM500Serial = "fune_m500_", *kM500OldSerial = "m500init";
constexpr const char* kM500UpdateDir = "/mnt/ud/funeos/update";
constexpr const char* kM500Ready = "grep -q ' /mnt/ud ' /proc/mounts && echo ready";
constexpr const char* kM500Start = "/mnt/ud/rootfs/start";
constexpr const char* kM500LinkPower = "/sys/bus/platform/devices/4e00000.ssusb/enable_l1_suspend";
constexpr const char* kFwLeft = "/data/funeos/fw.left";
constexpr const char* kFuneosSeq = "/etc/funeos/seq";
constexpr uint32_t kSigInsideSeq = 6002002;
constexpr const char* kM500Seq = "/mnt/ud/rootfs/etc/funeos/seq";
constexpr const char* kM500BoardFile = "/mnt/ud/rootfs/etc/funeos/board";
constexpr const char* kM500Rootfs = "/mnt/ud/rootfs";
constexpr const char* kM500Window = "/mnt/ud/funeos/install-window";
constexpr const char* kM500Battery = "/sys/class/power_supply/cw2015/capacity";

namespace m500_guess {
constexpr uint16_t kFastbootPids[] = {0xd00d};
constexpr uint16_t kAdbPids[] = {0x4e11}, kMtpAdbPids[] = {0x4ee2, 0x4ee6};
constexpr const char* kProduct = "HiBy RS8II";
constexpr uint16_t kInitPid = 0xd002, kInitBcd = 0x206;
constexpr const char* kDownloadMin = "134217728";
constexpr const char* kLoaderProduct = "khaje";
constexpr uint64_t kPartSizes[] = {0x6000000, 0x800000};
constexpr const char* kBrand = "HiBy";
constexpr const char* kDevice = "M500_MIKU";
constexpr const char *kFwProp = "ro.build.version.subversion", *kFwBuildProp = "ro.fota.version";
constexpr const char *kFwOldest = "1.30", *kFwTested = "1.41_20260825-1628";
constexpr const char* kMapParts[] = {"odm", "product", "system", "system_dlkm", "system_ext", "vendor", "vendor_dlkm"};
struct FwMap {
    const char* fw;
    uint64_t sectors[7];
};
constexpr FwMap kFwMaps[] = {
    {"1.20", {2688, 559944, 2466928, 856, 1552624, 1973016, 121936}},
    {"1.40", {2696, 559944, 2469312, 856, 1597608, 2017240, 122184}},
    {"1.41", {2696, 559944, 2469312, 856, 1654592, 2017240, 122184}},
    {"1.50", {2704, 559952, 2489040, 856, 1657848, 2142544, 122408}},
};
constexpr const char* kPartSha = "head -c {0} /dev/block/by-name/{1} | sha256sum";
}

enum class UnitKind {
    None,
    StockMtp,
    StockAdb,
    StockRecovery,
    Fastboot,
    Funeos,
    FuneosNoAdb,
    A30Sony,
    A30Funeos,
    A30Download,
    A40Sony,
    A40Funeos,
    A50Sony,
    A50Funeos,
    DX160Android,
    DX160Mtp,
    DX160Funeos,
    DX160Loader,
    DX160Maskrom,
    M500Android,
    M500Fastboot,
    M500Init
};
enum class Board { Any, A105, A30, DX160, M500 };

constexpr bool kDX160Ships = build_has("dx160");
constexpr bool kM500Ships = build_has("m500");

constexpr bool board_ships(Board b)
{
    return (b != Board::DX160 || kDX160Ships) && (b != Board::M500 || kM500Ships);
}

struct UnitPick {
    std::string state;
    UsbDevice dev;
    UnitKind kind = UnitKind::None;
    std::string why;
    int others = 0;
};

struct UnitSeen {
    UnitKind kind = UnitKind::None;
    bool sure = false;
    std::string why;
};

constexpr const char* kNoAdbNote = "On the player: Settings > connect > USB DEBUGGING: ON";
const char* unit_kind_name(UnitKind k);
UnitKind unit_kind(const UsbDevice& d);
UnitKind a345_mode(UsbDevice d);
Board unit_board(UnitKind k);
Board player_board(const std::string& p);
std::string player_label(const std::string& p);
std::string unit_player(UnitKind k);
std::vector<std::string> shipped_players();
bool stock_pid(uint16_t pid);
bool serial_form(const std::string& s);
UnitSeen unit_seen(const UsbDevice& d, const std::string& data, const std::string& bound, bool loader_busy, Board run,
                   bool download = false);
UnitPick unit_pick(const std::vector<UsbDevice>& list, const std::string& data, const std::string& bound,
                   bool loader_busy, Board run, bool download = false);
bool unit_serials(const std::string& data, std::vector<std::string>& out, std::string* why);
bool serial_unread(const UsbDevice& d);
std::string unit_tail(const UsbDevice& d);
std::string a30_cid(const uint8_t* cid, std::string& why);
std::string key_cid(const std::string& key);
bool unit_key_ok(const std::string& key);
std::string lower(std::string s);
std::string udev_command();
bool driver_missing(const UsbDevice& d, UnitKind k);
std::string no_driver_text(const UsbDevice& d);
std::string cmdline_value(const std::string& cmdline, const std::string& key);
std::string bootconfig_value(const std::string& text, const std::string& key);
bool cmdline_has(const std::string& cmdline, const std::string& word);
std::string prop_value(const std::string& text, const std::string& key);

class Adb;

struct ModelRead {
    bool answered = false, ready = false;
    std::string model, cause;
};

ModelRead model_read(Adb& a, bool recovery = false);

struct FuneosRead {
    std::string board, version, build, player, why;
    uint32_t seq = 0, player_seq = 0;
    bool read = false;
    uint32_t runs() const { return player_seq ? player_seq : seq; }
};

enum class Against { Unread, Older, Same, Newer };

FuneosRead funeos_read(Adb& a, const std::string& root = "");
Against funeos_against(const FuneosRead& f, uint32_t seq);

struct UnitStatus {
    std::string state, serial, usb_serial, mode, model, version, orientation, bootloader, devlock, fingerprint;
    std::vector<std::string> notes;
    FuneosRead fune;
};

struct StatusIo {
    Transport& usb;
    Clock& clock;
    Log& log;
    const AdbKey* key;
    const StockTable& stock;
    std::string data;
};

UnitStatus unit_status(StatusIo& io);
std::string status_text(const UnitStatus& s);

}
