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

constexpr const char* kMusicStays =
    *board::kUserArea ? "music on the player and the card stays" : "music on the card stays";
constexpr const char* kMusicLeftOut = *board::kUserArea ? "music on the player is not in the backup" : nullptr;

const std::vector<RescueRow> kTable = {
    {"bootfuneos", "boot funeos", kRescueA105, P::Top, S::Always, K::Boot, 0, P::None, nullptr, {}, 0, {kSwitchFuneos},
     A::Funeos},
    {"a105safe", "start in safe mode", kRescueA105, P::Top, S::Always, K::Boot, 0, P::None, nullptr, {}, 0,
     {kSwitchFuneos}, A::Safe},
    {"a105builtin", "built in player", kRescueA105, P::Top, S::Player, K::Boot, 0, P::None, nullptr, {}, 0,
     {"use the built in player?"}, A::BuiltIn, "the player update will be removed"},
    {"installcard", "install a105.upt", kRescueA105, P::Top, S::Own, K::Boot, 0, P::None, nullptr, {}, 0, {},
     A::Install},
    {"copylogs", "copy logs", kRescueA105, P::Top, S::Always, K::Boot, 0, P::None, nullptr, {}, 0,
     {"copy logs to the card?"}, A::Logs, "every log on the player, into funeos-logs",
     "pairings, logins and Wi-Fi passwords stay out"},
    {"a105settings", "settings", kRescueA105, P::Top, S::Always, K::Boot, 0, P::Settings, nullptr, {}, 0, {},
     A::Settings},
    {"a105data", "data", kRescueA105, P::Top, S::Always, K::Boot, 0, P::Data, nullptr, {}, 0, {}, A::Data},
    {"bootandroid", "boot android", kRescueA105, P::Top, S::Always, K::Boot, 0, P::None, nullptr, {}, 0,
     {kSwitchAndroid}, A::Android, kSwitchAndroidA105Body},
    {"fastboot", "reboot to fastboot", kRescueA105, P::Top, S::Always, K::Boot, 0, P::None, nullptr, {}, 0, {},
     A::Fastboot},
    {"a105off", "power off", kRescueA105, P::Top, S::Always, K::Boot, 0, P::None, nullptr, {}, 0, {}, A::PowerOff},

    {"start", "start fune", kRescueRec, P::Top, S::Start, K::Exit, 0, P::None, nullptr, {}, 0, {}, A::Row},
    {"safe", "start in safe mode", kRescueRec, P::Top, S::Safe, K::Write, 0, P::None, kRecHelper, {"safe"}, 10, {},
     A::Row},
    {"builtin", "built in player", kRescueRec, P::Top, S::Player, K::Write, 0, P::None, kPlslot,
     {"remove", "rescue"}, 30, {"use the built in player?"}, A::Row, "the player update will be removed"},
    {"repair", "repair storage", kRescueRec, P::Top, S::NoData, K::Write, 0, P::None, kRecHelper, {"repair"}, 300,
     {"repair storage?"}, A::Row, "checks the player's storage and keeps its data"},
    {"repairall", "repair storage", kRescueRec, P::Top, S::Unfixed, K::Write, 0, P::None, kRecHelper,
     {"repair", "all"}, 300, {"repair storage?"}, A::Row, "damaged files may be lost", "music on the card stays"},
    {"format", "format storage", kRescueRec, P::Top, S::Failed, K::Write, 0, P::None, kRecHelper, {"format"}, 300,
     {"format storage?"}, A::Row, "the internal storage will be erased, music included", "music on the card stays"},
    {"install", "install m500.upt", kRescueM500, P::Top, S::Image, K::Write, 0, P::None, kRecHelper,
     {"install", "m500.upt"}, 900, {"install m500.upt?"}, A::Row, "the version on the card, in place of this one"},
    {"install", "install dx160.upt", kRescueDx160, P::Top, S::Image, K::Write, 0, P::None, kRecHelper,
     {"install", "dx160.upt"}, 900, {"install dx160.upt?"}, A::Row, "the version on the card, in place of this one"},
    {"settings", "settings", kRescueRec, P::Top, S::Always, K::Page, 0, P::Settings, nullptr, {}, 0, {}, A::Row},
    {"data", "data", kRescueRec, P::Top, S::Always, K::Page, 0, P::Data, nullptr, {}, 0, {}, A::Row},
    {"logs", "copy logs", kRescueRec, P::Top, S::Always, K::Write, 0, P::None, kRecHelper, {"logs"}, 900,
     {"copy logs to the card?"}, A::Row, "every log on the player, into funeos-logs", "pairings and logins stay out"},
    {"reboot", "reboot", kRescueRec, P::Top, S::Always, K::Exit, 11, P::None, nullptr, {}, 0, {}, A::Row},
    {"poweroff", "power off", kRescueRec, P::Top, S::Always, K::Exit, 12, P::None, nullptr, {}, 0, {}, A::Row},

    {"start", "start fune", kRescueMenu, P::Top, S::Start, K::Exit, 0, P::None, nullptr, {}, 0, {}, A::Row},
    {"safe", "start in safe mode", kRescueMenu, P::Top, S::Start, K::Exit, 10, P::None, nullptr, {}, 0, {}, A::Row},
    {"builtin", "built in player", kRescueMenu, P::Top, S::Player, K::Write, 0, P::None, kPlslot,
     {"remove", "rescue"}, 30, {"use the built in player?"}, A::Row, "the player update will be removed"},
    {"install", "install ap80.upt", kRescueAp80, P::Top, S::Upt, K::Exit, 13, P::None, nullptr, {}, 0,
     {"install ap80.upt?"}, A::Row, "the version on the card, in place of this one"},
    {"reboot", "reboot", kRescueVR, P::Top, S::Reboot, K::Exit, 11, P::None, nullptr, {}, 0, {}, A::Row},
    {"settings", "settings", kRescueMenu, P::Top, S::Always, K::Page, 0, P::Settings, nullptr, {}, 0, {}, A::Row},
    {"data", "data", kRescueMenu, P::Top, S::Always, K::Page, 0, P::Data, nullptr, {}, 0, {}, A::Row},
    {"logs", "copy logs", kRescueFlat, P::Top, S::Always, K::Write, 0, P::None, kDatafw, {"logs", "<logs>"}, 180,
     {"copy logs to the card?"}, A::Row, "every log on the player, into funeos-logs", "pairings and logins stay out"},
    {"reboot", "reboot", kRescueFlat, P::Top, S::Always, K::Exit, 11, P::None, nullptr, {}, 0, {}, A::Row},
    {"logspage", "logs", kRescueNw, P::Top, S::Always, K::Page, 0, P::Logs, nullptr, {}, 0, {}, A::Row},
    {"poweroff", "power off", kRescueFlat | kRescueNw, P::Top, S::Always, K::Exit, 12, P::None, nullptr, {}, 0, {},
     A::Row},
    {"firmware", "firmware", kRescueVR, P::Top, S::Always, K::Page, 0, P::Firmware, nullptr, {}, 0, {}, A::Row},
    {"poweroff", "power off", kRescueVR, P::Top, S::NoStart, K::Exit, 12, P::None, nullptr, {}, 0, {}, A::Row},

    {"brightness", "brightness", kRescueData, P::Settings, S::Data, K::Set, 0, P::None, nullptr, {}, 0, {}, A::Row},
    {"screenOffSeconds", "screen off after", kRescueData, P::Settings, S::Data, K::Set, 0, P::None, nullptr, {}, 0, {},
     A::Row},
    {"maxVolume", "max volume", kRescueData, P::Settings, S::Data, K::Set, 0, P::None, nullptr, {}, 0, {}, A::Row},
    {"startscreen", "boot logo", kRescueA105, P::Settings, S::Always, K::Write, 0, P::None, kAbrefill,
     {"bootscreen", "fune"}, 60, {"use the fune boot logo?"}, A::Row,
     "in place of Sony's warning"},
    {"reset", "reset", kRescueData, P::Settings, S::Data, K::Page, 0, P::Reset, nullptr, {}, 0, {}, A::Row},
    {"settingsback", "back", kRescueData, P::Settings, S::Always, K::Back, 0, P::Top, nullptr, {}, 0, {}, A::Row},
    {"set", "settings", kRescueData, P::Settings, S::Never, K::Write, 0, P::None, kDatafw, {"set"}, 10, {}, A::Row},

    {"backup", "back up to the card", kRescueVR, P::Data, S::DataCard, K::Write, 0, P::None, kCardfw, {"backup"}, 300,
     {"back up to the card?"}, A::Row, "Wi-Fi, Bluetooth pairings and logins are left out"},
    {"backup", "back up to the card", kRescueNw | kRescueA105 | kRescueRec | kRescueR4, P::Data, S::DataCard, K::Write,
     0, P::None, kDatafw, {"backup", "<backup>"}, 300, {"back up to the card?"}, A::Row,
     "Wi-Fi, Bluetooth pairings and logins are left out", kMusicLeftOut},
    {"backup", "back up to the card", kRescueAp80, P::Data, S::DataCard, K::Write, 0, P::None, kDatafw,
     {"backup", "<backup>"}, 300, {"back up to the card?"}, A::Row, "Bluetooth pairings and logins are left out"},
    {"restore", "restore", kRescueData, P::Data, S::Restore, K::Page, 0, P::Backups, nullptr, {}, 0, {}, A::Row},
    {"keepold", "use the older copy", kRescueData, P::Data, S::KeepOld, K::Write, 0, P::None, kDatafw, {"takeold"}, 30,
     {"use the older copy?"}, A::Row, "the newer copy stays on the player"},
    {"logspage", "logs", kRescueVR, P::Data, S::Always, K::Page, 0, P::Logs, nullptr, {}, 0, {}, A::Row},
    {"usb", "usb", kRescueVR, P::Data, S::Always, K::Page, 0, P::Usb, nullptr, {}, 0, {}, A::Row},
    {"databack", "back", kRescueData, P::Data, S::Always, K::Back, 0, P::Top, nullptr, {}, 0, {}, A::Row},

    {"resetdevice", "reset device settings", kRescueData, P::Reset, S::Data, K::Write, 0, P::None, kDatafw,
     {"reset", "device"}, 10, {"reset device settings?"}, A::Row,
     "back to default: brightness, screen, power, output, keys", "volume limits, USB and Bluetooth too"},
    {"resetuser", "reset user settings", kRescueData, P::Reset, S::Data, K::Write, 0, P::None, kDatafw,
     {"reset", "user"}, 10, {"reset user settings?"}, A::Row,
     "back to default: EQ choice, playback, display, services", "EQ presets, correction EQ and queues stay"},
    {"factory", "factory reset", kRescueData, P::Reset, S::Factory, K::Write, 0, P::None, kDatafw, {"factory"}, 120,
     {"factory reset?"}, A::Row, "all fune data will be erased, logins and pairings too", kMusicStays},
    {"resetback", "back", kRescueData, P::Reset, S::Always, K::Back, 0, P::Settings, nullptr, {}, 0, {}, A::Row},

    {"storage", "usb storage", kRescueVR, P::Usb, S::Card, K::Exit, 15, P::None, nullptr, {}, 0, {}, A::Row},
    {"usbdebug", "usb debugging", kRescueVR, P::Usb, S::Data, K::Write, 0, P::None, kDatafw,
     {"usbdebug", "on"}, 10, {"usb debugging on?"}, A::Row, "adb is on from the next start"},
    {"usbback", "back", kRescueVR, P::Usb, S::Always, K::Back, 0, P::Data, nullptr, {}, 0, {}, A::Row},

    {"logs", "copy logs", kRescueVR, P::Logs, S::Always, K::Write, 0, P::None, kCardfw, {"logs"}, 180,
     {"copy logs to the card?"}, A::Row, "every log on the player, into funeos-logs",
     "pairings, logins and Wi-Fi passwords stay out"},
    {"logsback", "back", kRescueVR, P::Logs, S::Always, K::Back, 0, P::Data, nullptr, {}, 0, {}, A::Row},

    {"logs", "copy logs", kRescueNw, P::Logs, S::Always, K::Write, 0, P::None, kDatafw, {"logs", "<logs>"}, 180,
     {"copy logs to the card?"}, A::Row, "every log on the player, into funeos-logs",
     "pairings, logins and Wi-Fi passwords stay out"},
    {"logsback", "back", kRescueNw, P::Logs, S::Always, K::Back, 0, P::Top, nullptr, {}, 0, {}, A::Row},

    {"stopstorage", "stop usb storage", kRescueVR | kRescueFlat | kRescueNw, P::Storage, S::Always, K::Exit, 14,
     P::None, nullptr, {}, 0, {}, A::Row},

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

    {"restoretar", "restore", kRescueData, P::Backups, S::Never, K::Write, 0, P::None, kDatafw, {"restore"}, 300,
     {"restore this backup?"}, A::Row, nullptr, "EQ, sound and volume settings stay"},
    {"backupsback", "back", kRescueData, P::Backups, S::Always, K::Back, 0, P::Data, nullptr, {}, 0, {}, A::Row},

    {"more", "more", kRescueData, P::None, S::Always, K::More, 0, P::None, nullptr, {}, 0, {}, A::Row},
    {"topback", "back", kRescueData, P::None, S::Always, K::Back, 0, P::Top, nullptr, {}, 0, {}, A::Row},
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
    if (n == "a30" || n == "a40" || n == "a50")
        return kRescueNw;
    return n == "v1"      ? kRescueV1
           : n == "r1"    ? kRescueR1
           : n == "a105"  ? kRescueA105
           : n == "m500"  ? kRescueM500
           : n == "ap80"  ? kRescueAp80
           : n == "dx160" ? kRescueDx160
           : n == "r4"    ? kRescueR4
                          : 0;
}

std::vector<std::string> rescue_power_items()
{
    if (rescue_board() == kRescueNw)
        return {"screen off", "power off"};
    if (rescue_board() == kRescueA105)
        return {"power off"};
    return {"screen off", "power off", "reboot"};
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
        return (v.data || v.save) && v.card_rw;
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
    case S::NoData:
        return (!v.mounted || !v.start) && v.unfixed != "check" && v.unfixed != "failed";
    case S::Safe:
        return v.data && v.system;
    case S::Unfixed:
        return v.unfixed == "check" || v.unfixed == "failed";
    case S::Failed:
        return v.unfixed == "failed" || v.unfixed == "empty";
    case S::Upt:
        return v.card && v.image;
    case S::Own:
        return v.own;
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
            out.back().asks = {!v.upt_older.empty()     ? "install older " + v.upt_older + "?"
                               : !v.upt_version.empty() ? "install " + v.upt_version + "?"
                                                        : "install " + v.upt + "?"};
        } else if (v.mounted && (r.show == S::Unfixed || r.show == S::Failed)) {
            out.back().sub = !v.start    ? "some data can still be read, but not backed up"
                             : v.card_rw ? "back up to the card first, under data"
                             : v.card    ? "back up first, with a card that is not read only"
                                         : "back up first, with a card in the player";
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
    bool rec = (rescue_board() & kRescueRec) && strcmp(r.helper, kDatafw) == 0;
    av.push_back(rec ? kRecHelper : r.helper);
    for (const char* a : r.args)
        if (a)
            av.push_back(strcmp(a, "<board>") == 0    ? board::kName
                         : strcmp(a, "<logs>") == 0   ? std::string(board::kMount) + "/funeos-logs"
                         : strcmp(a, "<backup>") == 0 ? std::string(board::kMount) + "/funeos-backup"
                                                      : a);
    av.insert(av.end(), more.begin(), more.end());
    return av;
}

namespace {

std::vector<int> rows_hs(const RecoveryPage& page, const std::vector<RecoveryPage::Row>& rows)
{
    std::vector<int> h(rows.size());
    for (size_t i = 0; i < rows.size(); i++)
        h[i] = page.row_h(rows[i]);
    return h;
}

int sum_h(const std::vector<int>& h, size_t from, size_t to)
{
    int s = 0;
    for (size_t i = from; i < to && i < h.size(); i++)
        s += h[i];
    return s;
}

int page_row_h(const RecoveryPage& page, const char* id)
{
    const RescueRow* m = rescue_row(id);
    return m ? page.row_h(rescue_page_row(*m)) : 0;
}

std::vector<int> list_starts(const std::vector<int>& h, int tail, int more, int room)
{
    if (h.empty() || sum_h(h, 0, h.size()) + tail <= room)
        return {0};
    std::vector<int> from;
    for (size_t i = 0; i < h.size();) {
        from.push_back((int)i);
        int used = more + tail;
        size_t k = i;
        while (k < h.size() && used + h[k] <= room)
            used += h[k++];
        i = std::max(k, i + 1);
    }
    return from;
}

std::string list_line(const RescueList& l, size_t items)
{
    if (l.pages == 1)
        return "";
    return std::to_string(l.from + 1) + " to " + std::to_string(l.to) + " of " + std::to_string(items);
}

}

RescueList rescue_list(const RecoveryPage& page, const std::vector<RecoveryPage::Row>& items,
                       const std::vector<RecoveryPage::Row>& back, int at, bool split,
                       const std::function<std::string(const std::string&)>& line_of)
{
    std::vector<int> h = rows_hs(page, items), bh = rows_hs(page, back);
    int tail = sum_h(bh, 0, bh.size()), more = page_row_h(page, "more");
    auto range = [&](const std::string& line) {
        RescueList l;
        l.line = line;
        std::vector<int> from = list_starts(h, tail, more, page.line_room(line, split));
        l.pages = (int)from.size();
        int p = std::max(0, at) % l.pages;
        l.from = from[(size_t)p];
        l.to = p + 1 < l.pages ? from[(size_t)p + 1] : (int)items.size();
        return l;
    };
    auto fits = [&](const RescueList& l) {
        return sum_h(h, (size_t)l.from, (size_t)l.to) + (l.pages > 1 ? more : 0) + tail <=
               page.line_room(line_of(list_line(l, items.size())), split);
    };
    std::vector<RescueList> tried;
    std::string paged;
    bool settled = false;
    for (int pass = 0; pass < 3 && !settled; pass++) {
        RescueList l = range(line_of(paged));
        bool seen = false;
        for (const RescueList& t : tried)
            seen = seen || (t.from == l.from && t.to == l.to && t.pages == l.pages);
        tried.push_back(l);
        paged = list_line(l, items.size());
        settled = line_of(paged) == l.line;
        if (seen)
            break;
    }
    RescueList out = tried.back();
    if (!settled) {
        int best = -1;
        for (const RescueList& t : tried)
            if (t.to - t.from > best && fits(t)) {
                out = t;
                best = t.to - t.from;
            }
        for (const RescueList& t : tried)
            if (best < 0 && t.to - t.from < out.to - out.from)
                out = t;
    }
    out.line = line_of(list_line(out, items.size()));
    out.rows.assign(items.begin() + out.from, items.begin() + out.to);
    if (out.pages > 1)
        if (const RescueRow* m = rescue_row("more"))
            out.rows.push_back(rescue_page_row(*m));
    return out;
}

#ifndef FD_ALSA
int rescue_list_at(const RecoveryPage& page, const std::vector<RecoveryPage::Row>& items,
                   const std::vector<RecoveryPage::Row>& back, int item, bool split,
                   const std::function<std::string(const std::string&)>& line_of)
{
    for (int at = 0; at < (int)items.size(); at++) {
        RescueList l = rescue_list(page, items, back, at, split, line_of);
        if (item >= l.from && item < l.to)
            return at;
        if (l.pages == 1)
            break;
    }
    return 0;
}
#endif

RescueList rescue_top(const RecoveryPage& page, const std::vector<RecoveryPage::Row>& rows, int at,
                      const std::string& line)
{
    RescueList out;
    out.line = line;
    std::vector<int> from = list_starts(rows_hs(page, rows), 0, page_row_h(page, "more"), page.line_room(line, false));
    out.pages = (int)from.size();
    int p = std::max(0, at) % out.pages;
    out.from = from[(size_t)p];
    out.to = p + 1 < out.pages ? from[(size_t)p + 1] : (int)rows.size();
    out.rows.assign(rows.begin() + out.from, rows.begin() + out.to);
    if (out.pages > 1)
        if (const RescueRow* m = rescue_row(p + 1 < out.pages ? "more" : "topback"))
            out.rows.push_back(rescue_page_row(*m));
    return out;
}

RescueList rescue_fit_rows(const RecoveryPage& page, const std::vector<RecoveryPage::Row>& rows, int at,
                           const std::string& line)
{
    std::vector<int> h = rows_hs(page, rows);
    if (sum_h(h, 0, h.size()) <= page.line_room(line, false)) {
        RescueList out;
        out.rows = rows;
        out.line = line;
        out.to = (int)rows.size();
        return out;
    }
    std::vector<RecoveryPage::Row> items, back;
    for (const RecoveryPage::Row& r : rows) {
        const RescueRow* t = rescue_row(r.id);
        (t && t->kind == K::Back ? back : items).push_back(r);
    }
    RescueList l = rescue_list(page, items, back, at, false, [&line](const std::string&) { return line; });
    l.rows.insert(l.rows.end(), back.begin(), back.end());
    return l;
}

std::vector<RecoveryPage::Row> recovery_rows(const std::string& confirm, bool player, bool own)
{
    RescueView v;
    v.player = player;
    v.own = own;
    std::vector<RecoveryPage::Row> out;
    for (const RescueRow& r : kTable) {
        if (r.kind != K::Boot || !rescue_shown(r, v))
            continue;
        out.push_back(rescue_page_row(r));
        bool asks = confirm == r.id || (r.act == A::Safe && confirm == "bootfuneos");
        if (r.act != A::BuiltIn && r.act != A::Install && r.act != A::Logs && !asks)
            out.back().asks.clear();
    }
    return out;
}

}
