#include "rescuerows.h"

#include <algorithm>
#include <cstring>
#include <string_view>

#include "../board/board.h"
#include "../sys/fwlist.h"
#include "size.h"
#include "switchwords.h"

namespace fd {

namespace {

using A = RecoveryPage::Act;
using K = RescueKind;
using P = RescuePage;
using S = RescueShow;

const std::vector<RescueRow> kTable = {
    {"bootfuneos", "boot funeos", kRescueA105, P::Top, S::Always, K::Boot, 0, P::None, nullptr, {}, 0, {kSwitchFuneos},
     A::Funeos},
    {"a105builtin", "built in player", kRescueA105, P::Top, S::Player, K::Boot, 0, P::None, nullptr, {}, 0,
     {"use the built in player?"}, A::BuiltIn, "this removes the player update"},
    {"installcard", "install a105.upt", kRescueA105, P::Top, S::Always, K::Boot, 0, P::None, nullptr, {}, 0,
     {"install a105.upt?"}, A::Install},
    {"copylogs", "copy logs", kRescueA105, P::Top, S::Always, K::Boot, 0, P::None, nullptr, {}, 0,
     {"copy logs to the card?"}, A::Logs, "into funeos-logs"},
    {"bootandroid", "boot android", kRescueA105, P::Top, S::Always, K::Boot, 0, P::None, nullptr, {}, 0,
     {kSwitchAndroid}, A::Android, kSwitchAndroidA105Body},
    {"fastboot", "reboot to fastboot", kRescueA105, P::Top, S::Always, K::Boot, 0, P::None, nullptr, {}, 0, {},
     A::Fastboot},
    {"a105off", "power off", kRescueA105, P::Top, S::Always, K::Boot, 0, P::None, nullptr, {}, 0, {}, A::PowerOff},

    {"start", "start fune", kRescueM500 | kRescueAp80, P::Top, S::Always, K::Exit, 0, P::None, nullptr, {}, 0, {},
     A::Row},
    {"repair", "repair storage", kRescueM500, P::Top, S::NoData, K::Write, 0, P::None, kM500Rec, {"repair"}, 300,
     {"repair storage?"}, A::Row, "checks the dap's storage and keeps its data"},
    {"install", "install m500.upt", kRescueM500, P::Top, S::Image, K::Write, 0, P::None, kM500Rec,
     {"install", "m500.upt"}, 900, {"install m500.upt?"}, A::Row, "the version on the card, in place of this one"},
    {"install", "install ap80.upt", kRescueAp80, P::Top, S::Upt, K::Exit, 13, P::None, nullptr, {}, 0,
     {"install ap80.upt?"}, A::Row, "the version on the card, in place of this one"},
    {"logs", "copy logs", kRescueM500, P::Top, S::CardRw, K::Write, 0, P::None, kM500Rec, {"logs"}, 120,
     {"copy logs to the card?"}, A::Row, "into funeos-logs"},
    {"logs", "copy logs", kRescueAp80, P::Top, S::CardRw, K::Write, 0, P::None, kDatafw, {"logs", "<logs>"}, 120,
     {"copy logs to the card?"}, A::Row, "into funeos-logs"},
    {"fulllogs", "copy full logs", kRescueM500, P::Top, S::CardRw, K::Write, 0, P::None, kM500Rec, {"logs", "full"},
     300, {"copy full logs?"}, A::Row, "every log on the dap, into funeos-logs", "pairings and logins stay out"},
    {"reboot", "reboot", kRescueM500 | kRescueAp80, P::Top, S::Always, K::Exit, 11, P::None, nullptr, {}, 0, {},
     A::Row},
    {"poweroff", "power off", kRescueM500 | kRescueAp80, P::Top, S::Always, K::Exit, 12, P::None, nullptr, {}, 0, {},
     A::Row},

    {"start", "start fune", kRescueVR, P::Top, S::Start, K::Exit, 0, P::None, nullptr, {}, 0, {}, A::Row},
    {"safe", "start in safe mode", kRescueVR, P::Top, S::Start, K::Exit, 10, P::None, nullptr, {}, 0, {}, A::Row},
    {"builtin", "built in player", kRescueVR, P::Top, S::Player, K::Write, 0, P::None, kPlslot,
     {"remove", "rescue"}, 30, {"use the built in player?"}, A::Row, "this removes the player update"},
    {"reboot", "reboot", kRescueVR, P::Top, S::Reboot, K::Exit, 11, P::None, nullptr, {}, 0, {}, A::Row},
    {"settings", "settings", kRescueVR, P::Top, S::Always, K::Page, 0, P::Settings, nullptr, {}, 0, {}, A::Row},
    {"data", "data", kRescueVR, P::Top, S::Always, K::Page, 0, P::Data, nullptr, {}, 0, {}, A::Row},
    {"firmware", "firmware", kRescueVR, P::Top, S::Always, K::Page, 0, P::Firmware, nullptr, {}, 0, {}, A::Row},
    {"poweroff", "power off", kRescueVR, P::Top, S::NoStart, K::Exit, 12, P::None, nullptr, {}, 0, {}, A::Row},

    {"brightness", "brightness", kRescueVR, P::Settings, S::Data, K::Set, 0, P::None, nullptr, {}, 0, {}, A::Row},
    {"screenOffSeconds", "screen off after", kRescueVR, P::Settings, S::Data, K::Set, 0, P::None, nullptr, {}, 0, {},
     A::Row},
    {"maxVolume", "max volume", kRescueVR, P::Settings, S::Data, K::Set, 0, P::None, nullptr, {}, 0, {}, A::Row},
    {"reset", "reset", kRescueVR, P::Settings, S::Data, K::Page, 0, P::Reset, nullptr, {}, 0, {}, A::Row},
    {"settingsback", "back", kRescueVR, P::Settings, S::Always, K::Back, 0, P::Top, nullptr, {}, 0, {}, A::Row},
    {"set", "settings", kRescueVR, P::Settings, S::Never, K::Write, 0, P::None, kDatafw, {"set"}, 10, {}, A::Row},

    {"backup", "back up to the card", kRescueVR, P::Data, S::DataCard, K::Write, 0, P::None, kCardfw, {"backup"}, 300,
     {"back up to the card?"}, A::Row, "Wi-Fi, Bluetooth pairings and logins are left out"},
    {"restore", "restore", kRescueVR, P::Data, S::Restore, K::Page, 0, P::Backups, nullptr, {}, 0, {}, A::Row},
    {"keepold", "use the older copy", kRescueVR, P::Data, S::KeepOld, K::Write, 0, P::None, kDatafw, {"takeold"}, 30,
     {"use the older copy?"}, A::Row, "the newer copy stays on the dap"},
    {"logspage", "logs", kRescueVR, P::Data, S::DataCard, K::Page, 0, P::Logs, nullptr, {}, 0, {}, A::Row},
    {"usb", "usb", kRescueVR, P::Data, S::Always, K::Page, 0, P::Usb, nullptr, {}, 0, {}, A::Row},
    {"databack", "back", kRescueVR, P::Data, S::Always, K::Back, 0, P::Top, nullptr, {}, 0, {}, A::Row},

    {"resetdevice", "reset device settings", kRescueVR, P::Reset, S::Data, K::Write, 0, P::None, kDatafw,
     {"reset", "device"}, 10, {"reset device settings?"}, A::Row,
     "back to default: brightness, screen, power, output, keys", "volume limits, USB and Bluetooth too"},
    {"resetuser", "reset user settings", kRescueVR, P::Reset, S::Data, K::Write, 0, P::None, kDatafw,
     {"reset", "user"}, 10, {"reset user settings?"}, A::Row,
     "back to default: EQ choice, playback, display, services", "EQ presets, ear profile, queues stay"},
    {"factory", "factory reset", kRescueVR, P::Reset, S::Factory, K::Write, 0, P::None, kDatafw, {"factory"}, 120,
     {"factory reset?"}, A::Row, "erases all fune data, logins and pairings too", "music on the card stays"},
    {"resetback", "back", kRescueVR, P::Reset, S::Always, K::Back, 0, P::Settings, nullptr, {}, 0, {}, A::Row},

    {"storage", "usb storage", kRescueVR, P::Usb, S::Card, K::Exit, 15, P::None, nullptr, {}, 0, {}, A::Row},
    {"usbdebug", "usb debugging", kRescueVR, P::Usb, S::Data, K::Write, 0, P::None, kDatafw,
     {"usbdebug", "on"}, 10, {"usb debugging on?"}, A::Row, "adb is on from the next start"},
    {"usbback", "back", kRescueVR, P::Usb, S::Always, K::Back, 0, P::Data, nullptr, {}, 0, {}, A::Row},

    {"logs", "copy logs", kRescueVR, P::Logs, S::DataCard, K::Write, 0, P::None, kCardfw, {"logs"}, 60,
     {"copy logs to the card?"}, A::Row, "into funeos-logs"},
    {"fulllogs", "copy full logs", kRescueVR, P::Logs, S::DataCard, K::Write, 0, P::None, kCardfw, {"logs", "full"},
     180, {"copy full logs?"}, A::Row, "every log on the dap, into funeos-logs",
     "pairings, logins, Wi-Fi keys stay out"},
    {"logsback", "back", kRescueVR, P::Logs, S::Always, K::Back, 0, P::Data, nullptr, {}, 0, {}, A::Row},

    {"stopstorage", "stop usb storage", kRescueVR | kRescueAp80, P::Storage, S::Always, K::Exit, 14, P::None, nullptr,
     {}, 0, {}, A::Row},

    {"restorek", "put the safe version back", kRescueVR, P::Firmware, S::RestoreK, K::Write, 0, P::None, kCardfw,
     {"place", "<board>", "K"}, 300, {"put the safe version back?"}, A::Row},
    {"stock", "install recovery file", kRescueVR, P::Firmware, S::Stock, K::Exit, 13, P::None, nullptr, {}, 0, {},
     A::Row, kNoRecordBody},
    {"firmwareback", "back", kRescueVR, P::Firmware, S::Always, K::Back, 0, P::Top, nullptr, {}, 0, {}, A::Row},

    {"flashk", "safe version", kRescueVR, P::Firmware, S::Never, K::Read, 13, P::None, kCardfw, {"check", "<board>"},
     60, {}, A::Row},
    {"resolve", "firmware", kRescueVR, P::Firmware, S::Never, K::Write, 0, P::None, kCardfw, {"resolve", "<board>"},
     60, {}, A::Row},
    {"keeproot", "firmware", kRescueVR, P::Firmware, S::Never, K::Write, 0, P::None, kCardfw,
     {"keeproot", "<board>"}, 300, {}, A::Row},
    {"fwlist", "firmware", kRescueVR, P::Firmware, S::Never, K::Read, 0, P::None, kFwsig, {"--list"}, 5, {}, A::Row},
    {"fwcheck", "firmware", kRescueVR, P::Firmware, S::Never, K::Read, 0, P::None, kFwsig, {}, 120, {}, A::Row},
    {"fwchain", "firmware", kRescueVR, P::Firmware, S::Never, K::Read, 0, P::None, kFwsig, {"--check"}, 120, {},
     A::Row},
    {"flash", "firmware", kRescueVR, P::Firmware, S::Never, K::Write, 13, P::None, kCardfw, {"flash", "<board>"}, 300,
     {}, A::Row},
    {"keepk", "firmware", kRescueVR, P::Firmware, S::Never, K::Write, 0, P::None, kCardfw, {"keepk", "<board>"}, 300,
     {}, A::Row},
    {"moveupdate", "update.upt", kRescueVR, P::Firmware, S::Never, K::Write, 0, P::None, kCardfw,
     {"moveupdate", "<board>"}, 60, {}, A::Row},
    {"plbattery", "battery", kRescueVR, P::Firmware, S::Never, K::Read, 0, P::None, kDatafw, {"battery"}, 10, {},
     A::Row},
    {"plinstall", "player", kRescueVR, P::Firmware, S::Never, K::Write, 0, P::None, kPlslot,
     {"install", "<board>"}, 300, {}, A::Row},
    {"plquiet", "player", kRescueVR, P::Firmware, S::Never, K::Write, 0, P::None, kPlslot,
     {"install", "--quiet", "<board>"}, 300, {}, A::Row},
    {"plback", "player", kRescueVR, P::Firmware, S::Never, K::Write, 0, P::None, kPlslot,
     {"install", "--back", "<board>"}, 300, {}, A::Row},

    {"restoretar", "restore", kRescueVR, P::Backups, S::Never, K::Write, 0, P::None, kDatafw, {"restore"}, 300,
     {"restore this backup?"}, A::Row, nullptr, "EQ, balance and volume limits stay"},
    {"backupsback", "back", kRescueVR, P::Backups, S::Always, K::Back, 0, P::Data, nullptr, {}, 0, {}, A::Row},

    {"more", "more", kRescueVR | kRescueA105, P::None, S::Always, K::More, 0, P::None, nullptr, {}, 0, {},
     A::Row},
    {"topback", "back", kRescueVR, P::None, S::Always, K::Back, 0, P::Top, nullptr, {}, 0, {}, A::Row},
};

}

RecoveryPage::Row rescue_page_row(const RescueRow& r)
{
    RecoveryPage::Row row{r.id, r.title, r.act, {}, "", {}};
    for (const char* a : r.asks)
        if (a)
            row.asks.push_back(a);
    row.body = r.body ? r.body : "";
    row.sub = r.sub ? r.sub : "";
    return row;
}

const char* rescue_page_name(RescuePage p)
{
    switch (p) {
    case P::Top:
        return "top";
    case P::Settings:
        return "settings";
    case P::Data:
        return "data";
    case P::Reset:
        return "reset";
    case P::Usb:
        return "usb";
    case P::Firmware:
        return "firmware";
    case P::Backups:
        return "backups";
    case P::Storage:
        return "storage";
    case P::Logs:
        return "logs";
    case P::None:
        return "none";
    }
    return "none";
}

const char* rescue_page_header(RescuePage p)
{
    switch (p) {
    case P::Backups:
        return "restore";
    case P::Storage:
        return "usb storage";
    case P::Top:
    case P::None:
        return "recovery";
    default:
        return rescue_page_name(p);
    }
}

uint8_t rescue_board()
{
    constexpr std::string_view n = board::kName;
    return n == "v1"     ? kRescueV1
           : n == "r1"   ? kRescueR1
           : n == "a105" ? kRescueA105
           : n == "m500" ? kRescueM500
           : n == "ap80" ? kRescueAp80
                         : 0;
}

const std::vector<RescueRow>& rescue_table() { return kTable; }

const RescueRow* rescue_row(const char* id)
{
    for (const RescueRow& r : kTable)
        if (strcmp(r.id, id) == 0 && (r.boards & rescue_board()))
            return &r;
    return nullptr;
}

bool rescue_shown(const RescueRow& r, const RescueView& v)
{
    switch (r.show) {
    case S::Always:
        return true;
    case S::Never:
        return false;
    case S::Start:
        return v.start;
    case S::NoStart:
        return !v.start;
    case S::Reboot:
        return !v.start || v.reboot;
    case S::Card:
        return v.card;
    case S::Data:
        return v.data;
    case S::DataCard:
        return v.data && v.card_rw;
    case S::Restore:
        return v.data && v.card && !v.kept_two && v.backups > 0;
    case S::KeepOld:
        return v.data && v.kept_two;
    case S::Factory:
        return v.data && !v.kept_two;
    case S::RestoreK:
        return v.card_rw && v.k == RescueK::Restore;
    case S::Stock:
        return v.card_rw && v.k == RescueK::Stock;
    case S::Player:
        return v.player;
    case S::Image:
        return v.data && v.card && v.image;
    case S::CardRw:
        return v.data && v.card_rw;
    case S::NoData:
        return !v.data;
    case S::Upt:
        return v.card && v.image;
    }
    return false;
}

std::vector<RecoveryPage::Row> rescue_rows(RescuePage page, const RescueView& v)
{
    std::vector<RecoveryPage::Row> out;
    for (const RescueRow& r : kTable) {
        if (r.page != page || !(r.boards & rescue_board()) || !rescue_shown(r, v))
            continue;
        out.push_back(rescue_page_row(r));
        std::string upt = std::string(board::kName) + ".upt";
        if (strcmp(r.id, "restorek") == 0) {
            out.back().body = upt + " goes back to " + (v.k_version.empty() ? "the safe version" : v.k_version);
            out.back().sub = v.root_version.empty() ? "" : v.root_version + " moves to funeos-firmware";
        } else if (strcmp(r.id, "stock") == 0) {
            std::string f = v.stock_name.empty() ? upt : v.stock_name;
            out.back().title = "install " + f;
            out.back().asks = {"install " + f + "?"};
            if (v.stock_old)
                out.back().body = "too old to come back from";
        } else if (strcmp(r.id, "install") == 0 && !v.upt.empty()) {
            out.back().title = "install " + v.upt;
            out.back().asks = {"install " + v.upt + "?"};
        } else if (strcmp(r.id, "usbdebug") == 0) {
            out.back().value = v.usb_on ? "on" : "off";
            if (v.usb_on)
                out.back().asks.clear();
        } else if (r.kind == K::Set) {
            for (const auto& kv : v.set_values)
                if (kv.first == r.id)
                    out.back().value = kv.second;
        }
    }
    return out;
}

std::vector<std::string> rescue_argv(const RescueRow& r, const std::vector<std::string>& more)
{
    std::vector<std::string> av;
    if (!r.helper)
        return av;
    av.push_back(r.helper);
    for (const char* a : r.args)
        if (a)
            av.push_back(strcmp(a, "<board>") == 0  ? board::kName
                         : strcmp(a, "<logs>") == 0 ? std::string(board::kMount) + "/funeos-logs"
                                                    : a);
    av.insert(av.end(), more.begin(), more.end());
    return av;
}

int rescue_fit() { return (int)((canvas_h() - tok::contentTop) / sz().settingsPitch); }

int rescue_per_list() { return std::max(1, rescue_fit() - 2); }

int rescue_list_pages(int items)
{
    int per = rescue_per_list();
    return items <= per + 1 ? 1 : (items + per - 1) / per;
}

std::string rescue_list_line(int items, int at)
{
    int pages = rescue_list_pages(items), per = rescue_per_list();
    if (pages == 1)
        return "";
    int from = (at % pages) * per;
    return std::to_string(from + 1) + " to " + std::to_string(std::min(items, from + per)) + " of " +
           std::to_string(items);
}

std::vector<RecoveryPage::Row> rescue_list(const std::vector<RecoveryPage::Row>& items, int at)
{
    int per = rescue_per_list(), pages = rescue_list_pages((int)items.size());
    std::vector<RecoveryPage::Row> out;
    if (pages == 1) {
        out = items;
    } else {
        int from = (at % pages) * per;
        for (int i = from; i < from + per && i < (int)items.size(); i++)
            out.push_back(items[(size_t)i]);
        if (const RescueRow* m = rescue_row("more"))
            out.push_back(rescue_page_row(*m));
    }
    return out;
}

std::vector<RecoveryPage::Row> rescue_top(const std::vector<RecoveryPage::Row>& rows, int at)
{
    size_t per = (size_t)std::max(1, rescue_fit() - 1);
    if (rows.size() <= per + 1)
        return rows;
    bool first = at % 2 == 0;
    auto cut = rows.begin() + (std::ptrdiff_t)per;
    std::vector<RecoveryPage::Row> out(first ? rows.begin() : cut, first ? cut : rows.end());
    if (const RescueRow* m = rescue_row(first ? "more" : "topback"))
        out.push_back(rescue_page_row(*m));
    return out;
}

std::vector<RecoveryPage::Row> recovery_rows(const std::string& confirm, bool player)
{
    std::vector<RecoveryPage::Row> out;
    for (const RescueRow& r : kTable) {
        if (r.kind != K::Boot || (r.show == S::Player && !player))
            continue;
        out.push_back(rescue_page_row(r));
        if (r.act != A::BuiltIn && r.act != A::Install && r.act != A::Logs && confirm != r.id)
            out.back().asks.clear();
    }
    return out;
}

}
