#include <algorithm>
#include <arpa/inet.h>
#include <cstdio>
#include <iterator>
#include <utility>

#include "../core/logevent.h"
#include "../lib/playlog.h"
#include "../sys/wall.h"
#include "app.h"
#include "steps.h"
#include "switchwords.h"

namespace fd {

namespace {

constexpr const char* kDeviceSync = "device sync";
constexpr const char *kGoStart = "\nstart", *kGoType = "\ntype", *kGoForget = "\nforget", *kGoUse = "\nuse",
                     *kGoInside = "\ninside", *kGoOthers = "\nothers", *kGoOn = "\non", *kGoOff = "\noff", *kGoCancel = "\ncancel";
constexpr const char* kSyncModes[] = {"add only", "same on all", "match this player"};
constexpr const char* kSyncPaths[] = {"\nadd", "\nsame", "\ncopy"};
constexpr size_t kAddressMost = 15;
constexpr uint32_t kFitCount = 99999;

struct KindRow {
    const char *word, *title;
};
constexpr KindRow kSyncKinds[] = {{"songs", "songs"},
                                  {"books", "books"},
                                  {"playlists", "playlists"},
                                  {"hearts", "favorites"},
                                  {"dislikes", "dislikes"},
                                  {"lyrics", "lyrics"},
                                  {"offsets", "lyrics offset"},
                                  {"covers", "album covers"},
                                  {"photos", "artist photos"},
                                  {"pins", "quickplay pins"},
                                  {"places", "book progress"},
                                  {"presets", "eq presets"},
                                  {"curves", "eq"},
                                  {"settings", "settings"},
                                  {"history", "play history"}};

std::string key_text(const WebKey& k) { return std::string((const char*)k.data(), k.size()); }

bool phase_runs(SyncPhase p)
{
    return p == SyncPhase::Meeting || p == SyncPhase::Group || p == SyncPhase::Summing || p == SyncPhase::Listing;
}

bool compares(const SyncMemberView& m)
{
    return m.linked && (phase_runs(m.phase) || m.phase == SyncPhase::Waiting ||
                        (m.phase == SyncPhase::Counted && !m.told));
}

struct Sum {
    uint32_t add = 0, replace = 0, remove = 0;
    void take(const SyncCounts& c)
    {
        add += c.add + c.other_add;
        replace += c.replace + c.ask + c.rename + c.marks_replace + c.eq + c.settings;
        remove += c.remove + c.lists_remove + c.marks_remove + c.fetched_remove;
    }
};

std::string words_of(const Sum& mine, const Sum& theirs)
{
    std::string s;
    auto part = [&s](uint32_t n, const char* what) {
        if (n)
            s += (s.empty() ? "" : ", ") + std::to_string(n) + what;
    };
    part(mine.add, " to add");
    part(mine.replace, " to replace");
    part(mine.remove, " to remove");
    if (s.empty())
        part(theirs.add + theirs.replace, " to send");
    if (s.empty())
        part(theirs.remove, " to remove");
    return s.empty() ? "up to date" : s;
}

std::string wait_word(const std::string& why)
{
    for (const char* w : {"playing", "scanning", "editing tags", "formatting card", "uploading", "usb file transfer",
                          "battery low", "no card", "failed"})
        if (why == w)
            return why;
    return why == "read only" ? "card read only" : why == "no room" ? "card full" : "not ready";
}

std::string copy_word(const SyncMemberView& m)
{
    return std::to_string(m.landed + m.missed) + " of " + std::to_string(m.songs);
}

std::string pair_word(SyncPairEnd e, const std::string& who)
{
    switch (e) {
    case SyncPairEnd::None:
        return "";
    case SyncPairEnd::Cancelled:
    case SyncPairEnd::Refused:
        return who + " said no";
    case SyncPairEnd::Lost:
    case SyncPairEnd::Late:
        return "no answer";
    case SyncPairEnd::Failed:
        return "not reachable";
    case SyncPairEnd::OtherGroup:
        return who + " is in another group";
    case SyncPairEnd::Full:
        return "group is full";
    case SyncPairEnd::Clocks:
        return "set the same date";
    case SyncPairEnd::Busy:
        return "busy, try again";
    case SyncPairEnd::Newer:
        return "update needed";
    }
    return "";
}

const char* no_word(SyncNo n)
{
    switch (n) {
    case SyncNo::None:
        return "";
    case SyncNo::GroupFull:
        return "group is full";
    case SyncNo::OutsFull:
        return "too many turned off";
    case SyncNo::CardsFull:
        return "card list full";
    case SyncNo::NoStamp:
        return "no date set";
    }
    return "";
}

SyncSheet sheet_of(SettingsPage::Key k)
{
    using K = SettingsPage::Key;
    switch (k) {
    case K::SyncNow:
        return SyncSheet::Info;
    case K::SyncAdd:
        return SyncSheet::Near;
    case K::SyncPlayers:
        return SyncSheet::Players;
    case K::SyncMode:
        return SyncSheet::Mode;
    case K::SyncRemoves:
        return SyncSheet::Removes;
    case K::SyncCard:
        return SyncSheet::Card;
    case K::SyncWhat:
        return SyncSheet::What;
    default:
        return SyncSheet::None;
    }
}

}

const SyncMemberView* App::sync_member(const WebKey& key) const
{
    for (const SyncMemberView& m : sync_v_.members)
        if (m.key == key)
            return &m;
    return nullptr;
}

size_t App::sync_others() const
{
    return (size_t)std::count_if(sync_v_.members.begin(), sync_v_.members.end(),
                                 [](const SyncMemberView& m) { return !m.me; });
}

std::string App::sync_date(int64_t ms) const
{
    std::tm t = wall_tm(ms / 1000 + (playlog_ && playlog_->has_zone() ? playlog_->zone_s() : 0));
    char b[32];
    snprintf(b, sizeof b, "%04d-%02d-%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
    return b;
}

std::string App::sync_source() const
{
    if (sync_v_.mode != SyncMode::Primary || sync_v_.primary == sync_v_.me)
        return "";
    const SyncMemberView* m = sync_member(sync_v_.primary);
    return m ? m->name : "";
}

int App::sync_mode_at() const
{
    return sync_v_.mode == SyncMode::Fill             ? 0
           : sync_v_.mode == SyncMode::Sync           ? 1
           : sync_v_.primary == sync_v_.me            ? 2
                                                      : -1;
}

bool App::sync_kind_out(const std::string& what) const
{
    return std::any_of(sync_v_.own.outs.begin(), sync_v_.own.outs.end(),
                       [&what](const SyncOut& o) { return !o.lifted && o.what == what; });
}

SyncStat App::sync_stat() const
{
    const SyncView& v = sync_v_;
    auto any = [&v](auto f) {
        return std::any_of(v.members.begin(), v.members.end(), [&f](const SyncMemberView& m) { return !m.me && f(m); });
    };
    if (!v.keys.empty())
        return v.keys == kSyncNewer ? SyncStat::Newer : SyncStat::Unread;
    if (!v.ready)
        return SyncStat::Starting;
    if (!v.serving && v.waits == "formatting card")
        return SyncStat::Waits;
    if (!v.serving)
        return !v.net.empty()                 ? SyncStat::Failed
               : wifi_page_.model().connected ? SyncStat::Starting
                                              : SyncStat::NoNetwork;
    if (!v.grouped)
        return SyncStat::Alone;
    if (v.ahead || any([](const SyncMemberView& m) { return m.linked && m.clash != SyncClash::None; }))
        return SyncStat::Clash;
    bool linked = any([](const SyncMemberView& m) { return m.linked; });
    if (linked && (!v.waits.empty() || any([](const SyncMemberView& m) {
            return m.linked && !m.waits.empty() && m.waits != "failed";
        })))
        return SyncStat::Waits;
    if (any([](const SyncMemberView& m) { return m.phase == SyncPhase::Failed || (m.linked && m.waits == "failed"); }))
        return SyncStat::Failed;
    if (any([](const SyncMemberView& m) { return m.phase == SyncPhase::Taking; }))
        return SyncStat::Copies;
    if (any([](const SyncMemberView& m) { return m.phase == SyncPhase::Giving; }))
        return SyncStat::Sends;
    if (any(compares))
        return SyncStat::Runs;
    return linked ? SyncStat::Counts : SyncStat::Away;
}

std::string App::sync_now_word() const
{
    switch (sync_stat()) {
    case SyncStat::Starting:
        return "starting";
    case SyncStat::Unread:
        return "list damaged";
    case SyncStat::Newer:
        return "update needed";
    case SyncStat::NoNetwork:
        return "no network";
    case SyncStat::Alone:
        return "not paired";
    case SyncStat::Clash:
        return "wrong date";
    case SyncStat::Waits:
        return sync_v_.waits == "no card" ? "no card" : "busy";
    case SyncStat::Runs:
        return "comparing";
    case SyncStat::Copies:
        for (const SyncMemberView& m : sync_v_.members)
            if (m.phase == SyncPhase::Taking)
                return copy_word(m);
        return "comparing";
    case SyncStat::Sends:
        return "sending";
    case SyncStat::Failed:
        return "failed";
    case SyncStat::Away:
        return "none nearby";
    case SyncStat::Counts:
        break;
    }
    Sum mine, theirs;
    for (const SyncMemberView& m : sync_v_.members)
        if (!m.me && m.linked) {
            mine.take(m.mine);
            theirs.take(m.theirs);
        }
    uint32_t n = mine.add + mine.replace + mine.remove;
    return n ? count_label(n, "change", "changes") : words_of(mine, theirs);
}

std::string App::sync_member_word(const SyncMemberView& m) const
{
    if (m.stranger)
        return "not paired any more";
    if (m.newer)
        return "update needed";
    if (m.phase == SyncPhase::Failed)
        return "failed";
    if (!m.linked)
        return "not nearby";
    if (m.clash == SyncClash::Theirs)
        return "wrong date " + sync_date((int64_t)(m.time.highest >> 16));
    if (m.clash != SyncClash::None && m.time.wall >= 0)
        return "date is " + sync_date(m.time.wall);
    if (!m.waits.empty())
        return wait_word(m.waits);
    if (m.clash != SyncClash::None)
        return "wrong date";
    if (m.phase == SyncPhase::Taking)
        return "copying " + copy_word(m);
    if (m.phase == SyncPhase::Giving)
        return "sending";
    if (compares(m))
        return "comparing";
    Sum mine, theirs;
    mine.take(m.mine);
    theirs.take(m.theirs);
    std::string s = words_of(mine, theirs);
    if (m.missed)
        s += ", " + std::to_string(m.missed) + " not copied";
    if (m.lacks)
        s += ", card full";
    return s;
}

std::string App::sync_card_word() const
{
    uint64_t in = sync_v_.card_in, own = sync_v_.own.card;
    if (!in)
        return "no card";
    return in == own ? "synced" : !own && *board::kUserArea ? "not synced" : "another card";
}

bool App::sync_pairs() const
{
    const SyncPairView& p = sync_v_.pair;
    return p.end == SyncPairEnd::None && (p.open || p.out || p.pressed);
}

size_t App::sync_near() const
{
    return (size_t)std::count_if(sync_v_.near.begin(), sync_v_.near.end(),
                                 [](const SyncNear& n) { return n.visible && !n.member; });
}

void App::sync_rows()
{
    using K = SettingsPage::Key;
    const SyncView& v = sync_v_;
    sync_stale_ = false;
    sync_net_ = wifi_page_.model().connected;
    std::vector<LedPage::LRow> r;
    auto row = [&r](K k, const char* title, const std::string& value, std::vector<std::string> words,
                    bool mixed = false) {
        if (mixed)
            for (std::string& w : words)
                w = row_upper(w);
        r.push_back({k, title, value, std::move(words), mixed});
    };
    std::string most = std::to_string(kFitCount);
    SyncStat s = sync_stat();
    row(K::SyncNow, "sync now", sync_now_word(),
        {"starting", "list damaged", "update needed", "no network", "not paired", "wrong date", "busy", "no card", "comparing",
         "sending", most + " of " + most, "failed", "none nearby", "up to date", most + " to send", most + " to remove", most + " changes"});
    size_t near = sync_near();
    if (s != SyncStat::Unread && s != SyncStat::Newer)
        row(K::SyncAdd, "add a player",
            s == SyncStat::Starting    ? "starting"
            : s == SyncStat::NoNetwork ? "no network"
            : !v.serving               ? "failed"
            : sync_pairs()             ? "asking"
            : near                     ? std::to_string(near) + " nearby"
                                       : "searching",
            {"starting", "no network", "failed", "asking", "searching", "16 nearby"});
    if (v.grouped) {
        size_t n = sync_others();
        row(K::SyncPlayers, "players", n ? count_label((uint32_t)n, "player", "players") : "none",
            {"none", "1 player", std::to_string(kSyncMembers - 1) + " players"});
        std::string from = sync_source();
        std::vector<std::string> modes(std::begin(kSyncModes), std::end(kSyncModes));
        int at = sync_mode_at();
        row(K::SyncMode, "mode", at >= 0 ? kSyncModes[at] : row_upper("match ") + from, modes, at < 0);
        if (v.mode != SyncMode::Fill)
            row(K::SyncRemoves, "also remove here", v.own.removes ? "on" : "off", {"on", "off"});
        row(K::SyncCard, "card", sync_card_word(), {"synced", "another card", "no card", "not synced"});
        size_t out = (size_t)std::count_if(v.own.outs.begin(), v.own.outs.end(),
                                           [](const SyncOut& o) { return !o.lifted; });
        row(K::SyncWhat, "what to sync", out ? std::to_string(out) + " off" : "all",
            {"all", std::to_string(kSyncOuts) + " off"});
    }
    sync_back_shown_ = sync_back();
    if (sync_back_shown_)
        row(K::SyncBack, "restore favorites and pins", "", {});
    if (v.ahead)
        row(K::SyncDate, "date was wrong", "fix", {"fix"});
    if (v.grouped)
        row(K::SyncLeave, "leave group", "", {});
    sync_page_.set_rows(r, now_);
}

std::vector<App::RowItem> App::sync_info() const
{
    std::vector<RowItem> out;
    const SyncView& v = sync_v_;
    auto line = [&out](const SyncMemberView& m, const std::string& value) {
        out.push_back({SettingsPage::Key::None, EqField::Type, m.name, value, key_text(m.key), true, true});
    };
    bool mine = false, apart = false;
    for (const SyncMemberView& m : v.members) {
        mine = mine || (m.linked && m.clash == SyncClash::Mine);
        apart = apart || (m.linked && m.clash == SyncClash::Apart);
    }
    if (!v.stuck.empty())
        out.push_back({SettingsPage::Key::None, EqField::Type, base_of(v.stuck), "not restored", "stuck", true, true});
    for (const SyncMemberView& m : v.members) {
        if (!m.me)
            continue;
        if (v.ahead || mine)
            line(m, "wrong date " + sync_date((int64_t)(v.time.highest >> 16)));
        else if (apart && v.time.wall >= 0)
            line(m, "date is " + sync_date(v.time.wall));
        else if (!v.waits.empty())
            line(m, wait_word(v.waits));
    }
    for (const SyncMemberView& m : v.members)
        if (!m.me)
            line(m, sync_member_word(m));
    return out;
}

std::vector<App::RowItem> App::sync_cards() const
{
    std::vector<RowItem> out;
    const SyncView& v = sync_v_;
    auto item = [&out](const char* title, const char* path) {
        out.push_back({SettingsPage::Key::None, EqField::Type, title, "", path});
    };
    if (!v.grouped)
        return out;
    if (v.card_in && v.card_in != v.own.card)
        item("use this card", kGoUse);
    if (*board::kUserArea && v.own.area && v.own.card)
        item("internal storage only", kGoInside);
    if (std::any_of(v.own.since.begin(), v.own.since.end(),
                    [&v](const SyncSince& s) { return s.storage && !v.own.holds(s.storage); }))
        item("forget other cards", kGoOthers);
    return out;
}

std::vector<App::RowItem> App::sync_items() const
{
    std::vector<RowItem> out;
    const SyncView& v = sync_v_;
    auto line = [&out](const std::string& s) {
        out.push_back({SettingsPage::Key::None, EqField::Type, s, "", "", true});
    };
    auto item = [&out](const std::string& title, const std::string& value, const std::string& path,
                       bool mixed = false) {
        out.push_back({SettingsPage::Key::None, EqField::Type, title, value, path, false, mixed});
    };
    switch (sheet_.sync) {
    case SyncSheet::None:
        break;
    case SyncSheet::Info:
        return v.grouped ? sync_info() : out;
    case SyncSheet::Remake:
        if (sync_stat() == SyncStat::Unread) {
            line("player list is damaged");
            item("pair again", "", kGoStart);
        }
        break;
    case SyncSheet::Near: {
        if (!v.serving)
            break;
        if (sync_pairs()) {
            item("cancel", "", kGoCancel);
            break;
        }
        std::vector<std::string> names;
        for (const SyncNear& n : v.near) {
            if (!n.visible || n.member)
                continue;
            bool twin = std::find(names.begin(), names.end(), n.name) != names.end();
            names.push_back(n.name);
            item(n.name.empty() ? n.ip : twin ? n.name + " " + n.ip : n.name, "", n.ip, true);
        }
        if (names.empty())
            line("open device sync on the other player too");
        item("type ip address", "", kGoType);
        break;
    }
    case SyncSheet::Players:
        for (const SyncMemberView& m : v.members)
            if (!m.me)
                item(m.name, m.linked ? "nearby" : "not nearby", key_text(m.key), true);
        break;
    case SyncSheet::Member:
        if (const SyncMemberView* m = sync_member(sync_key_); m && !m->me) {
            if (m->seen > 0)
                line("last seen " + sync_date(m->seen));
            item("forget", "", kGoForget);
        }
        break;
    case SyncSheet::Mode:
        for (size_t i = 0; v.grouped && i < std::size(kSyncModes); i++)
            item(kSyncModes[i], "", kSyncPaths[i]);
        break;
    case SyncSheet::Removes:
        if (v.grouped && v.mode != SyncMode::Fill) {
            item("off", "", kGoOff);
            item("on", "", kGoOn);
        }
        break;
    case SyncSheet::Card:
        return sync_cards();
    case SyncSheet::What:
        for (size_t i = 0; v.grouped && i < std::size(kSyncKinds); i++) {
            std::string what = std::string("kind:") + kSyncKinds[i].word;
            item(kSyncKinds[i].title, sync_kind_out(what) ? "off" : "on", what);
        }
        break;
    }
    return out;
}

int App::sync_mark() const
{
    if (sheet_.sync == SyncSheet::Mode)
        return sync_mode_at();
    return sheet_.sync == SyncSheet::Removes ? (sync_v_.own.removes ? 1 : 0) : -1;
}

bool App::sync_goes() const
{
    const std::vector<SyncMemberView>& l = sync_v_.members;
    SyncStat s = sync_stat();
    return (s == SyncStat::Counts || s == SyncStat::Failed) &&
           std::any_of(l.begin(), l.end(), [](const SyncMemberView& m) { return !m.me && m.linked; });
}

bool App::sync_row_acts(SettingsPage::Key k) const
{
    using K = SettingsPage::Key;
    const SyncView& v = sync_v_;
    if (!sync_send_)
        return false;
    switch (k) {
    case K::SyncNow:
        return sync_stat() == SyncStat::Unread || (v.grouped && (sync_goes() || !sync_info().empty()));
    case K::SyncAdd:
        return v.serving;
    case K::SyncPlayers:
        return sync_others() > 0;
    case K::SyncCard:
        return !sync_cards().empty();
    case K::SyncMode:
    case K::SyncWhat:
    case K::SyncLeave:
        return v.grouped;
    case K::SyncRemoves:
        return v.grouped && v.mode != SyncMode::Fill;
    case K::SyncBack:
        return sync_back();
    case K::SyncDate:
        return v.ahead;
    default:
        return false;
    }
}

void App::sync_order(SyncAct act, const std::string& text, bool on, const WebKey& key)
{
    SyncOrder c;
    c.act = act;
    c.text = text;
    c.on = on;
    c.key = key;
    sync_send_->order(std::move(c));
}

void App::sync_act(LedPage::Act a, int64_t now)
{
    using K = SettingsPage::Key;
    if (a == LedPage::Act::Back) {
        pop_page(now);
        return;
    }
    K k = sync_page_.focus_key();
    if (a != LedPage::Act::Pick || !page_settled() || over_ != Over::None || !sync_row_acts(k))
        return;
    if (k == K::SyncNow && sync_goes())
        sync_order(SyncAct::Now);
    else if (k == K::SyncRemoves && style_on())
        sync_order(SyncAct::Removes, "", !sync_v_.own.removes);
    else if (k == K::SyncBack)
        sync_restore(now);
    else if (k == K::SyncDate)
        sync_ask(SyncDialog::Date, now);
    else if (k == K::SyncLeave)
        sync_ask(SyncDialog::Leave, now);
    else
        open_sync_sheet(k == K::SyncNow && sync_stat() == SyncStat::Unread ? SyncSheet::Remake : sheet_of(k), now);
}

void App::sync_restore(int64_t now)
{
    int n = sync_bring_back();
    sync_say(n < 0 ? "busy, try again" : n ? std::to_string(n) + " restored" : "nothing to restore", now);
}

bool App::sync_hold(int64_t now)
{
    using K = SettingsPage::Key;
    if (!paged() || !at_top(PageId::Sync) || !page_settled() || over_ != Over::None)
        return false;
    K k = sync_page_.focus_key();
    if (k == K::SyncBack || k == K::SyncDate || k == K::SyncLeave || (k == K::SyncRemoves && style_on()) || !sync_row_acts(k))
        return false;
    open_sync_sheet(k == K::SyncNow && sync_stat() == SyncStat::Unread ? SyncSheet::Remake : sheet_of(k), now);
    return over_ != Over::None;
}

void App::sync_titled(SyncSheet s)
{
    sheet_.sync = s;
    const SyncMemberView* m = s == SyncSheet::Member ? sync_member(sync_key_) : nullptr;
    sheet_.title = m ? m->name : sync_page_.focus_title();
}

void App::open_sync_sheet(SyncSheet s, int64_t now)
{
    sheet_ = SheetTarget{};
    sheet_.row_key = sync_page_.focus_key();
    sync_titled(s);
    std::vector<RowItem> items = sync_items();
    if (items.empty()) {
        sheet_ = SheetTarget{};
        return;
    }
    int m = sync_mark();
    begin_rows(m >= 0 ? items[(size_t)m] : RowItem{}, now);
}

void App::sync_turn(SyncSheet s, int64_t now)
{
    sync_titled(s);
    menu_turn({SettingsPage::Key::None, EqField::Type, "", "", key_text(sync_key_)}, now);
    if (!style_draws())
        return;
    over_moving_ = true;
    over_start_ = now;
    motion_begin(now);
}

void App::sync_accept(const RowItem& it, int64_t now)
{
    SyncSheet s = sheet_.sync;
    if (s == SyncSheet::What) {
        sync_order(it.value == "on" ? SyncAct::Exclude : SyncAct::Lift, it.path);
        return;
    }
    if (s == SyncSheet::Players) {
        for (const SyncMemberView& m : sync_v_.members)
            if (key_text(m.key) == it.path) {
                sync_key_ = m.key;
                sync_turn(SyncSheet::Member, now);
                return;
            }
        return;
    }
    if (s == SyncSheet::Near && it.path == kGoType) {
        close_row_sheet(true, now);
        open_keyboard(sync_address(), now);
        return;
    }
    bool asks = s == SyncSheet::Remake || s == SyncSheet::Member || (s == SyncSheet::Mode && it.path == kSyncPaths[2]);
    bool same = menu_.mark() >= 0 && menu_.focus() == menu_.mark();
    close_row_sheet(asks && !same, now);
    if (same)
        return;
    if (s == SyncSheet::Near && it.path == kGoCancel) {
        SyncOrder c;
        c.act = SyncAct::Answer;
        c.pair = sync_v_.pair.id;
        c.digits = sync_v_.pair.digits;
        sync_no_ = true;
        sync_send_->order(std::move(c));
    } else if (s == SyncSheet::Near) {
        sync_no_ = false;
        sync_order(SyncAct::Pair, it.path);
    } else if (s == SyncSheet::Remake) {
        sync_ask(SyncDialog::Remake, now);
    } else if (s == SyncSheet::Member) {
        sync_ask(SyncDialog::Forget, now);
    } else if (s == SyncSheet::Removes) {
        sync_order(SyncAct::Removes, "", it.path == kGoOn);
    } else if (s == SyncSheet::Card && it.path == kGoOthers) {
        sync_order(SyncAct::OtherCards);
    } else if (s == SyncSheet::Card) {
        if (it.path == kGoUse && !sync_v_.card_in)
            return;
        SyncOrder c;
        c.act = SyncAct::Card;
        c.storage = it.path == kGoUse ? sync_v_.card_in : 0;
        sync_send_->order(std::move(c));
    } else if (asks) {
        sync_ask(SyncDialog::Copy, now);
    } else {
        sync_mode(it.path == kSyncPaths[0] ? SyncMode::Fill : SyncMode::Sync);
    }
}

void App::sync_mode(SyncMode m)
{
    SyncOrder c;
    c.act = SyncAct::Mode;
    c.mode = m;
    sync_send_->order(std::move(c));
}

KbRequest App::sync_address() const
{
    KbRequest r;
    r.target = KbTarget::SyncAddress;
    r.title = "address";
    r.min = 1;
    r.max = kAddressMost;
    r.validate = [](const std::string& s) {
        in_addr a{};
        return inet_pton(AF_INET, s.c_str(), &a) == 1 ? std::string() : std::string("wrong address");
    };
    return r;
}

void App::sync_typed(const std::string& ip, int64_t now)
{
    if (!sync_send_)
        return;
    if (!sync_v_.serving || sync_pairs()) {
        sync_say(sync_v_.serving ? "busy, try again" : "no network", now);
        return;
    }
    sync_no_ = false;
    sync_order(SyncAct::Pair, ip);
}

void App::sync_ask(SyncDialog d, int64_t now)
{
    std::string title, lead, sub;
    bool named = false;
    switch (d) {
    case SyncDialog::Pair: {
        char b[16];
        snprintf(b, sizeof b, "%03u %03u", sync_digits_ / 1000 % 1000, sync_digits_ % 1000);
        title = std::string("pair with code ") + b + "?";
        lead = sync_pair_name();
        sub = "only if the codes match";
        named = true;
        break;
    }
    case SyncDialog::Forget: {
        const SyncMemberView* m = sync_member(sync_key_);
        if (!m)
            return;
        title = "forget player?";
        lead = m->name;
        named = true;
        break;
    }
    case SyncDialog::Leave: {
        size_t n = sync_others();
        title = "leave group?";
        if (n)
            lead = "songs stay on all players";
        break;
    }
    case SyncDialog::Copy:
        title = "make others match this player?";
        for (const SyncMemberView& m : sync_v_.members)
            if (!m.me)
                lead += (lead.empty() ? "" : ", ") + m.name;
        sub = lead.empty() ? "" : "their other songs will go to the trash";
        named = true;
        break;
    case SyncDialog::Date:
        title = "sync again with today's date?";
        lead = "deleted songs may return";
        break;
    case SyncDialog::Remake:
        title = "pair all players again?";
        break;
    }
    sync_ask_ = d;
    if (lead.empty()) {
        open_dialog(DialogKind::SyncAsk, title.c_str(), {kYes, kNo}, 1, now);
        return;
    }
    open_dialog(DialogKind::SyncAsk, title.c_str(), {lead, kYes, kNo}, 2, now, 1,
                sub.empty() ? std::vector<std::string>{} : std::vector<std::string>{sub});
    ask_.named = named;
}

bool App::sync_ask_live() const
{
    const SyncView& v = sync_v_;
    switch (sync_ask_) {
    case SyncDialog::Pair:
        return v.pair.open && !v.pair.pressed && sync_pair_same();
    case SyncDialog::Forget:
        return sync_member(sync_key_) != nullptr;
    case SyncDialog::Leave:
        return v.grouped;
    case SyncDialog::Copy:
        return v.grouped && sync_others() > 0;
    case SyncDialog::Date:
        return v.ahead;
    case SyncDialog::Remake:
        return sync_stat() == SyncStat::Unread;
    }
    return false;
}

void App::sync_reply(bool yes)
{
    sync_no_ = !yes;
    SyncOrder c;
    c.act = SyncAct::Answer;
    c.pair = sync_pair_id_;
    c.digits = sync_digits_;
    c.on = yes;
    sync_send_->order(std::move(c));
}

void App::sync_answer(bool yes)
{
    if (!sync_send_)
        return;
    if (sync_ask_ == SyncDialog::Pair) {
        sync_reply(yes);
        return;
    }
    if (!yes || !sync_ask_live())
        return;
    switch (sync_ask_) {
    case SyncDialog::Pair:
        break;
    case SyncDialog::Forget:
        sync_order(SyncAct::Forget, "", false, sync_key_);
        break;
    case SyncDialog::Leave:
        sync_order(SyncAct::Leave);
        break;
    case SyncDialog::Copy:
        sync_mode(SyncMode::Primary);
        break;
    case SyncDialog::Date:
        sync_order(SyncAct::StartOver);
        break;
    case SyncDialog::Remake:
        sync_order(SyncAct::Remake);
        break;
    }
}

std::string App::sync_pair_name() const
{
    const SyncPairView& p = sync_v_.pair;
    if (!p.name.empty())
        return p.name;
    for (const SyncNear& n : sync_v_.near)
        if (n.ip == p.ip && !n.name.empty())
            return n.name;
    return p.ip;
}

bool App::sync_pair_same() const
{
    const SyncPairView& p = sync_v_.pair;
    return p.gen == sync_asked_ && p.id == sync_pair_id_ && p.digits == sync_digits_;
}

bool App::sync_pair_up() const
{
    return over_ == Over::Dialog && dialog_ == DialogKind::SyncAsk && sync_ask_ == SyncDialog::Pair;
}

bool App::sync_typing() const { return kbd_.active() && kbd_.request().target == KbTarget::SyncAddress; }

bool App::sync_over() const
{
    return (over_ == Over::Sheet && sheet_.sync != SyncSheet::None) ||
           (over_ == Over::Dialog && (dialog_ == DialogKind::SyncAsk || sync_typing())) ||
           (over_ == Over::Keyboard && kbd_.request().target == KbTarget::SyncAddress);
}

bool App::sync_shut(int64_t now)
{
    if (!sync_over())
        return false;
    if (over_closing_)
        return true;
    if (over_ == Over::Sheet) {
        close_row_sheet(false, now);
    } else if (over_ == Over::Keyboard) {
        close_keyboard(now);
    } else {
        if (sync_typing())
            kbd_.close();
        dialog_dismiss(now);
    }
    return true;
}

SyncServe App::sync_want() const
{
    SyncServe s;
    s.open = sync_send_ && sync_open() && prefs().wifi_radio && !storage_;
    if (!s.open)
        return s;
    s.visible = at_top(PageId::Sync) && (over_ == Over::None || over_closing_ || sync_over());
    s.front = at_top(PageId::Sync);
    s.name = bt_own_name(bt_);
    const WifiModel& m = wifi_page_.model();
    if (m.connected) {
        s.ip = m.ip;
        s.dev = wifi_dev_;
    }
    s.on = !s.ip.empty() && !(sys_ && sys_->formatting());
    return s;
}

void App::sync_say(const std::string& text, int64_t now)
{
    if (!off_)
        toast_.show(now, kDeviceSync, text);
}

void App::set_sync_view(SyncView v, int64_t now)
{
    SyncView was = std::exchange(sync_v_, std::move(v));
    const SyncView& s = sync_v_;
    sync_stale_ = true;
    if (s.pair.gen != was.pair.gen && s.pair.end != SyncPairEnd::None && !std::exchange(sync_no_, false) && sync_open())
        sync_say(pair_word(s.pair.end, sync_pair_name()), now);
    if (s.no_gen != was.no_gen && s.no != SyncNo::None)
        sync_say(no_word(s.no), now);
    if (s.mode_gen != was.mode_gen) {
        int at = sync_mode_at();
        sync_say("mode: " + (at >= 0 ? std::string(kSyncModes[at]) : "match " + sync_source()), now);
    }
    if (s.joined != was.joined)
        sync_say(s.joined_here ? "paired with " + s.joined_name : s.joined_name + " joined", now);
    if (s.unsaved && !was.unsaved)
        sync_say("group not saved", now);
    if (s.lost && !was.lost)
        sync_say("no longer in the group", now);
    sync_marks_on();
}

void App::sync_open_page(int64_t now)
{
    if (!sync_send_ || !prefs().wifi_radio || sync_open() || !page_settled() || over_ != Over::None)
        return;
    sync_look();
    sync_rows();
    sync_page_.open(now);
    sync_opened_at_ = now;
    pd_page(PageId::Sync, now);
}

bool App::sync_leave(int64_t now)
{
    if (!sync_open() || (!paged() && phase_ != Phase::Np) || sync_shut(now))
        return false;
    return page_out(PageId::Sync, "sync_leave", now);
}

void App::sync_tick(int64_t now)
{
    if (!sync_send_ || !sync_open()) {
        sync_ask_wait_ = false;
        return;
    }
    if (sync_stale_ || sync_net_ != wifi_page_.model().connected || sync_back_shown_ != sync_back())
        sync_rows();
    if (!prefs().wifi_radio) {
        sync_ask_wait_ = false;
        sync_shut(now);
        return;
    }
    bool low = page_low();
    bool run = std::any_of(sync_v_.members.begin(), sync_v_.members.end(), [](const SyncMemberView& m) {
        return m.phase == SyncPhase::Summing || m.phase == SyncPhase::Listing || m.phase == SyncPhase::Taking ||
               m.phase == SyncPhase::Giving;
    });
    if (!run && !sync_pair_up() && (low || now - std::max(last_input_, sync_opened_at_) >= kWebIdleMs)) {
        if (sync_leave(now)) {
            log_event("funeos: device sync page closed, %s\n", low ? "battery low" : "idle");
            if (low && !off_)
                toast_.show(now, "device sync off", "");
        }
        return;
    }
    const SyncPairView& p = sync_v_.pair;
    if (p.open && !p.pressed && !sync_pair_same()) {
        sync_asked_ = p.gen;
        sync_pair_id_ = p.id;
        sync_digits_ = p.digits;
        sync_no_ = false;
        bool other = over_ == Over::Dialog && !over_closing_ && dialog_ != DialogKind::Power && !sync_pair_up();
        if (storage_ || other) {
            sync_reply(false);
            sync_say("pairing refused", now);
        } else {
            sync_ask_wait_ = true;
            if (sync_typing())
                kbd_.close();
            ask_clear("syncpair", now);
        }
    }
    if (!p.open || !sync_pair_same())
        sync_ask_wait_ = false;
    if (over_ == Over::Dialog && dialog_ == DialogKind::SyncAsk && !over_closing_ && !sync_ask_live())
        close_overlay(now);
    if (sync_ask_wait_ && !off_ && over_ == Over::None && page_settled()) {
        sync_ask_wait_ = false;
        touch_cut(now);
        sync_ask(SyncDialog::Pair, now);
        sync_pair_at_ = now;
        keys_drop_ = false;
        keys_touch_ = touch_live_;
    }
}

void App::style_sync_rows(style::SetModel& m) const
{
    if constexpr (board::kStyleUi) {
        using K = SettingsPage::Key;
        m.words = {kDeviceSync};
        m.rows.resize(1);
        for (const LedPage::LRow& l : sync_page_.rows()) {
            style::SetRow r;
            r.title = l.title;
            r.value = l.mixed ? style::cased("match ") + sync_source() : l.value;
            r.key = (int)l.key;
            r.acts = sync_row_acts(l.key);
            r.value_given = l.mixed;
            r.value_cut = true;
            if (l.key == K::SyncRemoves)
                style_switch(r, sync_v_.own.removes);
            m.rows[0].push_back(std::move(r));
        }
    }
}

}
