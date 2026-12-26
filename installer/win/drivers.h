#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "../core/usb.h"

namespace fd::inst {

struct FlowIo;

constexpr const char* kDriverGuid = "{99976949-2152-4273-AEE4-9B6B29ACF769}";
constexpr const char* kDriversFlag = "--drivers";
constexpr const char* kDriverDecline = "Installing the driver needs an administrator's password.";
constexpr const char* kDriverFailed = "Windows did not install the driver.";
constexpr const char* kDriverStillRuns =
    "The driver install has not ended after 10 minutes and may still be finishing. Wait a few minutes, then connect "
    "the player again.";
constexpr const char* kDriverRuns = "Installing the driver.";
constexpr const char* kDriverCliLoader =
    "Windows needs a driver for the player in bootloader mode. Type yes below, then select Yes in the Windows prompt. "
    "A standard account needs an administrator's password here.";
constexpr const char* kDriverHere = "Windows needs a driver for USB debugging. Select Install driver.";
constexpr const char* kDriverLoaderHere =
    "Windows needs a driver for the player in bootloader mode. Select Install driver.";
constexpr const char* kDriverCliHere = "Windows needs a driver for USB debugging. Type yes below.";
constexpr const char* kDriverCliLoaderHere =
    "Windows needs a driver for the player in bootloader mode. Type yes below.";
constexpr const char* kDriverDownloadHere =
    "Windows needs a driver for the player in download mode. Other MediaTek devices in download mode use the driver "
    "too, and Windows keeps it and its certificate. Select Install driver. Once the driver is installed, unplug the "
    "player and turn it off. Wait 10 s, then hold Play and Volume Down while you connect the cable. Keep holding them "
    "until you are told to let go.";
constexpr const char* kDriverCliDownload =
    "Windows needs a driver for the player in download mode. Other MediaTek devices in download mode use the driver "
    "too, and Windows keeps it and its certificate. Type yes below, then select Yes in the Windows prompt. A standard "
    "account needs an administrator's password here. Once the driver is installed, unplug the player and turn it off. "
    "Wait 10 s, then hold Play and Volume Down while you connect the cable. Keep holding them until you are told to "
    "let go.";
constexpr const char* kDriverCliDownloadHere =
    "Windows needs a driver for the player in download mode. Other MediaTek devices in download mode use the driver "
    "too, and Windows keeps it and its certificate. Type yes below. Once the driver is installed, unplug the player "
    "and turn it off. Wait 10 s, then hold Play and Volume Down while you connect the cable. Keep holding them until "
    "you are told to let go.";
constexpr const char* kDriverCliRk =
    "Windows needs a driver to read and write the player's storage. Other Rockchip devices that connect the same way "
    "use the driver too, and Windows keeps it and its certificate. Type yes below, then select Yes in the Windows "
    "prompt. A standard account needs an administrator's password here.";
constexpr const char* kDriverCliRkHere =
    "Windows needs a driver to read and write the player's storage. Other Rockchip devices that connect the same way "
    "use the driver too, and Windows keeps it and its certificate. Type yes below.";
constexpr const char* kDriverRkHere =
    "Windows needs a driver to read and write the player's storage. Other Rockchip devices that connect the same way "
    "use the driver too, and Windows keeps it and its certificate. Select Install driver.";
constexpr const char* kAdbCompat = "USB\\Class_ff&SubClass_42&Prot_01";
constexpr const char* kFastbootCompat = "USB\\Class_ff&SubClass_42&Prot_03";
constexpr const char* kMtkCompat = "USB\\VID_0E8D&PID_2000";
constexpr const char* kMtkInf = "funeos-0e8d-2000.inf";
constexpr const char* kRkCompat = "USB\\VID_2207&PID_330A";
constexpr const char* kRkInf = "funeos-2207-330a.inf";
constexpr const char* kM500Inf = "funeos-18d1-d00d.inf";
constexpr unsigned kDriverWaitMs = 600000;

struct DriverDev {
    uint16_t vid = 0, pid = 0;
    uint8_t mi = 0;
    bool composite = false;
    std::string compatible, desc;
};

struct DriverPkg {
    DriverDev dev;
    int from = -1;
    std::string inf;
};

struct DriverPolicy {
    bool stage_fastboot = false, stage_mtk = false, stage_rk = false, stage_m500 = false;
};

bool driver_dev(const UsbDevice& d, DriverDev& out);
std::string driver_id(const DriverDev& d);
bool driver_id_parse(const std::string& s, DriverDev& out);
std::vector<DriverPkg> driver_plan(const std::vector<DriverDev>& driverless, const std::vector<DriverDev>& wanted,
                                   const DriverPolicy& policy);
std::string driver_text(const DriverPkg& p);
std::string driver_refused(const std::string& arg);
std::string driver_other(const std::string& log);

#ifdef _WIN32
std::string driver_store_inf(const char* name);
std::string driver_service(uint16_t vid, uint16_t pid);
void driver_hooks(FlowIo& io);
int drivers_main(const std::vector<std::string>& args, bool dll_dirs);
bool drivers_pipe_write(const std::string& pipe, const std::string& text);
bool drivers_elevate(void* owner, const DriverDev& dev, bool here, std::string& log, std::string& why,
                     bool* again = nullptr);
#endif

}
