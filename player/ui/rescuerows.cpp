#include "rescuerows.h"

#include <algorithm>
#include <cstring>
#include <string_view>

#include "../board/board.h"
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
    {"bootandroid", "boot android", kRescueA105, P::Top, S::Always, K::Boot, 0, P::None, nullptr, {}, 0,
     {kSwitchAndroid}, A::Android},
    {"fastboot", "reboot to fastboot", kRescueA105, P::Top, S::Always, K::Boot, 0, P::None, nullptr, {}, 0, {},
     A::Fastboot},
    {"a105off", "power off", kRescueA105, P::Top, S::Always, K::Boot, 0, P::None, nullptr, {}, 0, {}, A::PowerOff},

    {"start", "start funeos", kRescueVR, P::Top, S::Start, K::Exit, 0, P::None, nullptr, {}, 0, {}, A::Row},
    {"data", "data", kRescueVR, P::Top, S::Always, K::Page, 0, P::Data, nullptr, {}, 0, {}, A::Row},
    {"usb", "usb", kRescueVR, P::Top, S::Always, K::Page, 0, P::Usb, nullptr, {}, 0, {}, A::Row},
    {"firmware", "firmware", kRescueVR, P::Top, S::Always, K::Page, 0, P::Firmware, nullptr, {}, 0, {}, A::Row},
    {"power", "power", kRescueVR, P::Top, S::Always, K::Page, 0, P::Power, nullptr, {}, 0, {}, A::Row},

    {"safe", "start safe", kRescueVR, P::Power, S::Start, K::Exit, 10, P::None, nullptr, {}, 0, {}, A::Row},
    {"reboot", "reboot", kRescueVR, P::Power, S::Always, K::Exit, 11, P::None, nullptr, {}, 0, {}, A::Row},
    {"poweroff", "power off", kRescueVR, P::Power, S::Always, K::Exit, 12, P::None, nullptr, {}, 0, {}, A::Row},
    {"powerback", "back", kRescueVR, P::Power, S::Always, K::Back, 0, P::Top, nullptr, {}, 0, {}, A::Row},

    {"backup", "backup to card", kRescueVR, P::Data, S::DataCard, K::Write, 0, P::None, kCardfw, {"backup"}, 300,
     {"back up to the card?"}, A::Row, "Wi-Fi, Bluetooth pairings and logins are left out", "back up", "cancel"},
    {"restore", "restore", kRescueVR, P::Data, S::Restore, K::Page, 0, P::Backups, nullptr, {}, 0, {}, A::Row},
    {"keepold", "keep old data", kRescueVR, P::Data, S::KeepOld, K::Write, 0, P::None, kDatafw, {"takeold"}, 30,
     {"keep old data?"}, A::Row},
    {"logs", "copy logs", kRescueVR, P::Data, S::DataCard, K::Write, 0, P::None, kCardfw, {"logs"}, 60,
     {"copy logs to the card?"}, A::Row, "into funeos-logs on the card", "copy logs", "cancel"},
    {"reset", "reset", kRescueVR, P::Data, S::Data, K::Page, 0, P::Reset, nullptr, {}, 0, {}, A::Row},
    {"databack", "back", kRescueVR, P::Data, S::Always, K::Back, 0, P::Top, nullptr, {}, 0, {}, A::Row},

    {"resetdevice", "reset device settings", kRescueVR, P::Reset, S::Data, K::Write, 0, P::None, kDatafw,
     {"reset", "device"}, 10, {"reset device settings?"}, A::Row,
     "brightness, screen, power, output and keys reset", "reset settings", "keep settings",
     "volume limits, USB and Bluetooth too"},
    {"resetuser", "reset user settings", kRescueVR, P::Reset, S::Data, K::Write, 0, P::None, kDatafw,
     {"reset", "user"}, 10, {"reset user settings?"}, A::Row,
     "EQ choice, playback, display and services reset", "reset settings", "keep settings",
     "EQ presets, ear profile, queues stay"},
    {"factory", "factory reset", kRescueVR, P::Reset, S::Factory, K::Write, 0, P::None, kDatafw, {"factory"}, 120,
     {"factory reset?"}, A::Row,
     "erases all funeOS data, logins and pairings too", "factory reset", "keep data", "music on the card stays"},
    {"resetback", "back", kRescueVR, P::Reset, S::Always, K::Back, 0, P::Data, nullptr, {}, 0, {}, A::Row},

    {"storage", "usb storage", kRescueVR, P::Usb, S::Card, K::Exit, 15, P::None, nullptr, {}, 0, {}, A::Row},
    {"usbdebug", "usb debugging on", kRescueVR, P::Usb, S::UsbDebug, K::Write, 0, P::None, kDatafw,
     {"usbdebug", "on"}, 10, {"usb debugging on?"}, A::Row, "adb comes at the next start", "turn on", "cancel"},
    {"usbback", "back", kRescueVR, P::Usb, S::Always, K::Back, 0, P::Top, nullptr, {}, 0, {}, A::Row},

    {"stopstorage", "stop usb storage", kRescueVR, P::Storage, S::Always, K::Exit, 14, P::None, nullptr, {}, 0, {},
     A::Row},

    {"flashk", "flash K", kRescueVR, P::Firmware, S::FlashK, K::Read, 13, P::None, kCardfw, {"check", "<board>"}, 60,
     {}, A::Row},
    {"restorek", "restore K", kRescueVR, P::Firmware, S::RestoreK, K::Write, 0, P::None, kCardfw,
     {"place", "<board>", "K"}, 300, {"restore K?"}, A::Row},
    {"stock", "stock recovery", kRescueVR, P::Firmware, S::Stock, K::Exit, 13, P::None, nullptr, {}, 0, {}, A::Row},
    {"images", "images", kRescueVR, P::Firmware, S::CardRw, K::Page, 0, P::Images, nullptr, {}, 0, {}, A::Row},
    {"firmwareback", "back", kRescueVR, P::Firmware, S::Always, K::Back, 0, P::Top, nullptr, {}, 0, {}, A::Row},

    {"resolve", "firmware", kRescueVR, P::Firmware, S::Never, K::Write, 0, P::None, kCardfw, {"resolve", "<board>"},
     60, {}, A::Row},
    {"keeproot", "firmware", kRescueVR, P::Firmware, S::Never, K::Write, 0, P::None, kCardfw,
     {"keeproot", "<board>"}, 300, {}, A::Row},
    {"statement", "images", kRescueVR, P::Images, S::Never, K::Read, 0, P::None, kFwsig, {"--statement"}, 10, {},
     A::Row},
    {"flash", "images", kRescueVR, P::Images, S::Never, K::Write, 13, P::None, kCardfw, {"flash", "<board>"}, 300, {},
     A::Row},
    {"imagesback", "back", kRescueVR, P::Images, S::Always, K::Back, 0, P::Firmware, nullptr, {}, 0, {}, A::Row},

    {"restoretar", "restore", kRescueVR, P::Backups, S::Never, K::Write, 0, P::None, kDatafw, {"restore"}, 300,
     {"restore this backup?"}, A::Row, nullptr, "restore", "keep current", "EQ, balance and volume limits stay"},
    {"backupsback", "back", kRescueVR, P::Backups, S::Always, K::Back, 0, P::Data, nullptr, {}, 0, {}, A::Row},

    {"more", "more", kRescueVR | kRescueA105, P::None, S::Always, K::More, 0, P::None, nullptr, {}, 0, {}, A::Row},
};

}

RecoveryPage::Row rescue_page_row(const RescueRow& r)
{
    RecoveryPage::Row row{r.id, r.title, r.act, {}, "", {}, r.yes ? r.yes : "", r.keep ? r.keep : ""};
    for (const char* a : r.asks)
        if (a)
            row.asks.push_back(a);
    row.body = r.body ? r.body : "";
    row.sub = r.sub ? r.sub : "";
    return row;
}

uint8_t rescue_board()
{
    constexpr std::string_view n = board::kName;
    return n == "v1" ? kRescueV1 : n == "r1" ? kRescueR1 : n == "a105" ? kRescueA105 : 0;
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
    case S::Card:
        return v.card;
    case S::CardRw:
        return v.card_rw;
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
    case S::UsbDebug:
        return v.data && !v.usb_on;
    case S::FlashK:
        return v.card_rw && v.k == RescueK::Flash;
    case S::RestoreK:
        return v.card_rw && v.k == RescueK::Restore;
    case S::Stock:
        return v.card_rw && v.k == RescueK::Stock;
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
        if (strcmp(r.id, "flashk") == 0) {
            out.back().value = v.k_version;
            out.back().asks = v.k_version.compare(0, 6, "older ") == 0
                                  ? std::vector<std::string>{v.k_version, "K takes no gate floor"}
                                  : std::vector<std::string>{"flash K " + v.k_version};
        } else if (strcmp(r.id, "stock") == 0) {
            out.back().asks = {"flash " + std::string(board::kName) + ".upt", "no K protects it"};
        } else if (strcmp(r.id, "images") == 0 && v.images >= 0)
            out.back().value = std::to_string(v.images);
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
            av.push_back(strcmp(a, "<board>") == 0 ? board::kName : a);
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

std::vector<RecoveryPage::Row> recovery_rows(int confirm_row)
{
    std::vector<RecoveryPage::Row> out;
    for (const RescueRow& r : kTable) {
        if (r.kind != K::Boot)
            continue;
        out.push_back(rescue_page_row(r));
        if ((int)out.size() - 1 != confirm_row)
            out.back().asks.clear();
    }
    return out;
}

}
