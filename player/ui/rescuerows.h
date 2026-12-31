#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "recoverypage.h"

namespace fd {

enum class RescuePage : uint8_t { Top, Settings, Data, Reset, Usb, Firmware, Backups, Storage, Logs, None };
enum class RescueKind : uint8_t { Exit, Read, Write, Page, Back, More, Boot, Set };
enum class RescueShow : uint8_t {
    Always,
    Never,
    Start,
    NoStart,
    Reboot,
    Card,
    Data,
    DataCard,
    Restore,
    KeepOld,
    Factory,
    RestoreK,
    Stock,
    Player,
    Image,
    NoData,
    Safe,
    Unfixed,
    Failed,
    Upt,
    Own,
};

constexpr uint8_t kRescueV1 = 1, kRescueR1 = 2, kRescueA105 = 4, kRescueM500 = 8, kRescueAp80 = 16, kRescueNw = 32,
                  kRescueDx160 = 64, kRescueR4 = 128, kRescueVR = kRescueV1 | kRescueR1,
                  kRescueFlat = kRescueAp80 | kRescueR4, kRescueRec = kRescueM500 | kRescueDx160,
                  kRescueMenu = kRescueVR | kRescueFlat | kRescueNw,
                  kRescueData = kRescueMenu | kRescueA105 | kRescueRec;
constexpr const char* kCardfw = "/usr/libexec/funeos-cardfw";
constexpr const char* kDatafw = "/usr/libexec/funeos-datafw";
constexpr const char* kFwsig = "/usr/bin/funeos-fwsig";
constexpr const char* kPlslot = "/usr/bin/funeos-plslot";
constexpr const char* kAbrefill = "/usr/bin/funeos-abrefill";
constexpr const char* kRecHelper = "/usr/libexec/funeos-rec";
constexpr const char* kRecMount = "/mnt/ud";
constexpr const char* kStorageOther = "the storage was set up by another firmware";
constexpr const char* kRootData = "/data";

struct RescueRow {
    const char* id;
    const char* title;
    uint8_t boards;
    RescuePage page;
    RescueShow show;
    RescueKind kind;
    int code;
    RescuePage to;
    const char* helper;
    std::array<const char*, 3> args;
    int bound_s;
    std::array<const char*, 2> asks;
    RecoveryPage::Act act;
    const char* body;
    const char* sub;
};

enum class RescueK : uint8_t { None, Flash, Restore, Stock };

struct RescueView {
    bool start = true, reboot = false;
    bool card = false, card_rw = false;
    bool mounted = false, data = false, kept_two = false, usb_on = false, player = false, image = false, own = true;
    bool system = false, save = false;
    int backups = 0;
    RescueK k = RescueK::None;
    bool stock_old = false;
    std::string k_version, root_version, stock_name;
    std::string upt, upt_version, upt_older, unfixed;
    std::vector<std::pair<std::string, std::string>> set_values;
};

const char* rescue_page_name(RescuePage p);
const char* rescue_page_header(RescuePage p);
uint8_t rescue_board();
std::vector<std::string> rescue_power_items();
const std::vector<RescueRow>& rescue_table();
const RescueRow* rescue_row(const char* id);
RecoveryPage::Row rescue_page_row(const RescueRow& r);
bool rescue_shown(const RescueRow& r, const RescueView& v);
std::vector<RecoveryPage::Row> rescue_rows(RescuePage page, const RescueView& v);
std::vector<std::string> rescue_argv(const RescueRow& r, const std::vector<std::string>& more = {});
struct RescueList {
    std::vector<RecoveryPage::Row> rows;
    std::string line;
    int from = 0, to = 0, pages = 1;
};
RescueList rescue_list(const RecoveryPage& page, const std::vector<RecoveryPage::Row>& items,
                       const std::vector<RecoveryPage::Row>& back, int at, bool split,
                       const std::function<std::string(const std::string&)>& line_of);
#ifndef FD_ALSA
int rescue_list_at(const RecoveryPage& page, const std::vector<RecoveryPage::Row>& items,
                   const std::vector<RecoveryPage::Row>& back, int item, bool split,
                   const std::function<std::string(const std::string&)>& line_of);
#endif
RescueList rescue_top(const RecoveryPage& page, const std::vector<RecoveryPage::Row>& rows, int at,
                      const std::string& line);
RescueList rescue_fit_rows(const RecoveryPage& page, const std::vector<RecoveryPage::Row>& rows, int at,
                           const std::string& line);
std::vector<RecoveryPage::Row> recovery_rows(const std::string& confirm, bool player, bool own);

}
