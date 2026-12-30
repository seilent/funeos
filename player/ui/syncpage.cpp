#include <algorithm>
#include <arpa/inet.h>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <utility>

#include "../core/logevent.h"
#include "../lib/playlog.h"
#include "../sys/wall.h"
#include "app.h"
#include "steps.h"
#include "switchwords.h"

namespace fd {

#if FD_SYNC

namespace {

constexpr const char* kDeviceSync = "device sync";
constexpr const char *kGoStart = "\nstart", *kGoType = "\ntype", *kGoForget = "\nforget", *kGoUse = "\nuse",
                     *kGoInside = "\ninside", *kGoOthers = "\nothers", *kGoOn = "\non", *kGoOff = "\noff", *kGoCancel = "\ncancel",
                     *kGoApply = "\napply", *kGoKeep = "\nkeep", *kGoLater = "\nlater", *kGoTheirs = "\ntheirs",
                     *kGoMine = "\nmine";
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

std::string words_of(const Sum& mine, const Sum& theirs, const char* there, bool web)
{
    std::vector<std::string> v;
    auto part = [&v](uint32_t n, const char* what) {
        if (n)
            v.push_back(std::to_string(n) + what);
    };
    part(mine.add, " to add");
    part(mine.replace, " to replace");
    part(mine.remove, " to remove");
    if (v.empty()) {
        part(theirs.add + theirs.replace, " to send");
        if (v.empty())
            part(theirs.remove, there);
        return v.empty() ? std::string() : v[0];
    }
    std::string s = v[0];
    for (size_t i = 1; i < v.size(); i++)
        s += (web && i + 1 == v.size() ? " and " : ", ") + v[i];
    return web ? s + " on this player" : v.size() == 1 ? s + " here" : "here: " + s;
}

std::string wait_word(const std::string& why)
{
    for (const char* w : {"playing", "scanning", "editing tags", "formatting card", "uploading", "usb file transfer",
                          "battery low", "no card"})
        if (why == w)
            return why;
    return why == "failed"      ? kSyncNoCheck
           : why == "read only" ? "card read only"
           : why == "no room"   ? "card full"
                                : "library not ready";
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
        return who + " declined";
    case SyncPairEnd::Lost:
    case SyncPairEnd::Late:
        return "no answer";
    case SyncPairEnd::Failed:
        return "could not pair";
    case SyncPairEnd::OtherGroup:
        return who + " is paired with others";
    case SyncPairEnd::Full:
        return "too many players";
    case SyncPairEnd::Clocks:
        return "dates differ";
    case SyncPairEnd::Busy:
        return "busy, try again";
    case SyncPairEnd::Newer:
        return "update this player";
    case SyncPairEnd::Older:
        return "update " + who;
    }
    return "";
}

const char* no_word(SyncNo n)
{
    switch (n) {
    case SyncNo::None:
        return "";
    case SyncNo::GroupFull:
        return "too many players";
    case SyncNo::OutsFull:
        return "too many items turned off";
    case SyncNo::CardsFull:
        return "too many cards";
    case SyncNo::NoStamp:
        return "no date set";
    case SyncNo::NotSaved:
        return "changes not saved";
    case SyncNo::Match:
        return "mode changed";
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
    case K::SyncDiffer:
        return SyncSheet::Differ;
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
    if (any([](const SyncMemberView& m) {
            return m.phase == SyncPhase::Failed || (m.linked && m.waits == "failed") || (*m.fault && compares(m));
        }))
        return SyncStat::Failed;
    if (any([](const SyncMemberView& m) { return m.phase == SyncPhase::Taking; }))
        return SyncStat::Copies;
    if (any([](const SyncMemberView& m) { return m.phase == SyncPhase::Giving; }))
        return SyncStat::Sends;
    if (any(compares))
        return SyncStat::Runs;
    return linked ? SyncStat::Counts : SyncStat::Away;
}

const SyncMemberView* App::sync_offers(bool differ) const
{
    const SyncMemberView* first = nullptr;
    bool past = false;
    for (const SyncMemberView& m : sync_v_.members) {
        if (differ ? m.differ.gen : m.offer.gen) {
            if (past)
                return &m;
            first = first ? first : &m;
        }
        past = past || m.key == (differ ? sync_differ_ : sync_later_);
    }
    return first;
}

std::string App::sync_offer_word(bool web) const
{
    uint32_t gone = 0, all = 0;
    bool first = false;
    for (const SyncMemberView& m : sync_v_.members) {
        gone += m.offer.removes();
        all += m.offer.all();
        first = first || (m.offer.gen && m.offer.first);
    }
    return first || gone != all ? std::to_string(all) + " to review"
                                : std::to_string(gone) + " to remove " + (web ? "on this player" : "here");
}

std::string App::sync_busy() const
{
    if (sync_v_.waits.empty())
        for (const SyncMemberView& m : sync_v_.members)
            if (!m.me && m.linked && !m.waits.empty() && m.waits != "failed")
                return m.name;
    return "";
}

std::string App::sync_now_word(bool web) const
{
    switch (sync_stat()) {
    case SyncStat::Starting:
        return "starting";
    case SyncStat::Unread:
        return "pair again";
    case SyncStat::Newer:
        return "update this player";
    case SyncStat::NoNetwork:
        return "no wi-fi";
    case SyncStat::Alone:
        return "not paired";
    case SyncStat::Clash:
        for (const SyncMemberView& m : sync_v_.members)
            if (!m.me && m.linked && (m.clash == SyncClash::Mine || m.clash == SyncClash::Theirs))
                return "wrong date";
        return sync_v_.ahead ? "wrong date" : "dates differ";
    case SyncStat::Waits: {
        const std::string who = sync_busy();
        return sync_v_.waits == "no card" ? "no card" : (who.empty() ? "this player" : who) + " is busy";
    }
    case SyncStat::Runs:
        return "checking";
    case SyncStat::Copies:
        for (const SyncMemberView& m : sync_v_.members)
            if (m.phase == SyncPhase::Taking)
                return copy_word(m);
        return "checking";
    case SyncStat::Sends:
        return "sending";
    case SyncStat::Failed:
        return "failed";
    case SyncStat::Away:
        return "none nearby";
    case SyncStat::Counts:
        break;
    }
    if (sync_offers(false))
        return sync_offer_word(web);
    Sum mine, theirs;
    bool left = false;
    for (const SyncMemberView& m : sync_v_.members)
        if (!m.me && m.linked) {
            mine.take(m.mine);
            theirs.take(m.theirs);
            left = left || !sync_left_words(m).empty();
        }
    if (const uint32_t n = mine.add + mine.replace + mine.remove)
        return std::to_string(n) + " to sync";
    const std::string s = words_of(mine, theirs, " to remove on others", web);
    return !s.empty() ? s : left ? "not all copied" : "up to date";
}

std::string App::sync_member_word(const SyncMemberView& m, bool web) const
{
    if (m.stranger)
        return "no longer paired";
    if (m.newer)
        return m.older ? "update needed" : "update this player";
    if (m.phase == SyncPhase::Failed)
        return sync_fault_words(m);
    if (!m.linked)
        return "not nearby";
    if (m.clash == SyncClash::Theirs)
        return "wrong date " + sync_date((int64_t)(m.time.highest >> 16));
    if (m.clash != SyncClash::None && m.time.wall >= 0)
        return "dates differ, " + sync_date(m.time.wall);
    if (!m.waits.empty())
        return wait_word(m.waits);
    if (m.clash != SyncClash::None)
        return "wrong date";
    if (m.phase == SyncPhase::Taking)
        return "copying " + copy_word(m);
    if (m.phase == SyncPhase::Giving)
        return "sending";
    if (compares(m))
        return *m.fault ? sync_fault_words(m) : "checking";
    Sum mine, theirs;
    mine.take(m.mine);
    theirs.take(m.theirs);
    const std::string s = words_of(mine, theirs, " to remove there", web), left = sync_left_words(m);
    return s.empty() ? (left.empty() ? "up to date" : left) : left.empty() ? s : s + ", " + left;
}

std::string App::sync_card_word() const
{
    uint64_t in = sync_v_.card_in, own = sync_v_.own.card;
    if (!in)
        return "no card";
    return in == own ? "in use" : !own && *board::kUserArea ? "not used" : "new card";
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
    sync_busy_ = s == SyncStat::Waits ? sync_busy() : "";
    row(K::SyncNow, "sync now", sync_busy_.empty() ? sync_now_word() : sync_busy_ + row_upper(" is busy"),
        {"starting", "pair again", "update this player", "no wi-fi", "not paired", "wrong date", "dates differ",
         "this player is busy", "no card", "checking", "sending", most + " of " + most, "failed", "none nearby",
         "not all copied", "up to date", most + " to send", most + " to remove here", most + " to remove on others",
         most + " to review", most + " to sync"},
        !sync_busy_.empty());
    uint32_t differ = 0;
    for (const SyncMemberView& m : v.members)
        differ += m.differ.count;
    if (differ)
        row(K::SyncDiffer, "different versions", std::to_string(differ), {most});
    size_t near = sync_near();
    if (s != SyncStat::Unread && s != SyncStat::Newer)
        row(K::SyncAdd, "add a player",
            s == SyncStat::Starting    ? "starting"
            : s == SyncStat::NoNetwork ? "no wi-fi"
            : !v.serving               ? "failed"
            : sync_pairs()             ? "waiting"
            : near                     ? std::to_string(near) + " nearby"
                                       : "searching",
            {"starting", "no wi-fi", "failed", "waiting", "searching", "16 nearby"});
    if (v.grouped) {
        size_t n = sync_others();
        row(K::SyncPlayers, "players", n ? std::to_string(n) : "none", {"none", std::to_string(kSyncMembers - 1)});
        std::string from = sync_source();
        std::vector<std::string> modes(std::begin(kSyncModes), std::end(kSyncModes));
        int at = sync_mode_at();
        row(K::SyncMode, "mode", at >= 0 ? kSyncModes[at] : row_upper("match ") + from, modes, at < 0);
        if (v.mode != SyncMode::Fill)
            row(K::SyncRemoves, "also remove here", v.own.removes ? "on" : "off", {"on", "off"});
        row(K::SyncCard, "card", sync_card_word(), {"in use", "new card", "no card", "not used"});
        size_t out = (size_t)std::count_if(v.own.outs.begin(), v.own.outs.end(),
                                           [](const SyncOut& o) { return !o.lifted; });
        row(K::SyncWhat, "what to sync", out ? std::to_string(out) + " off" : "all",
            {"all", std::to_string(kSyncOuts) + " off"});
    }
    sync_back_shown_ = sync_back();
    if (sync_back_shown_)
        row(K::SyncBack, "restore removed favorites and pins", "", {});
    if (v.ahead)
        row(K::SyncDate, "fix sync dates", "", {});
    if (v.grouped)
        row(K::SyncLeave, "unpair this player", "", {});
    sync_page_.set_rows(r, now_);
}

std::vector<App::RowItem> App::sync_info(bool web) const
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
        out.push_back({SettingsPage::Key::None, EqField::Type, base_of(v.stuck), "could not be restored", "stuck", true,
                       true});
    for (const SyncMemberView& m : v.members) {
        if (!m.me)
            continue;
        if (v.ahead || mine)
            line(m, "wrong date " + sync_date((int64_t)(v.time.highest >> 16)));
        else if (apart && v.time.wall >= 0)
            line(m, "dates differ, " + sync_date(v.time.wall));
        else if (!v.waits.empty())
            line(m, wait_word(v.waits));
        else if (!v.net.empty())
            line(m, "could not start");
    }
    for (const SyncMemberView& m : v.members)
        if (!m.me)
            line(m, sync_member_word(m, web));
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

std::vector<App::RowItem> App::sync_changes() const
{
    std::vector<RowItem> out;
    const SyncMemberView* m = sync_member(sync_key_);
    if (!m || !m->offer.gen)
        return out;
    const SyncOffer& o = m->offer;
    const std::string gen = std::to_string(o.gen);
    auto line = [&out](const char* title, uint32_t n) {
        if (n)
            out.push_back({SettingsPage::Key::None, EqField::Type, title, std::to_string(n), "", true});
    };
    auto item = [&](const char* title, const char* path) {
        out.push_back({SettingsPage::Key::None, EqField::Type, title, "", path, false, false, gen});
    };
    if (o.songs || o.replace)
        out.push_back({SettingsPage::Key::None, EqField::Type, "removed songs go to the trash", "", "", true});
    line("songs to remove", o.songs);
    line("songs to replace", o.replace);
    line("playlists to remove", o.lists);
    line("playlist entries to remove", o.rows);
    line("favorites to remove", o.hearts);
    line("dislikes to remove", o.dislikes);
    line("quickplay pins to remove", o.pins);
    line("lyrics offset to remove", o.offsets);
    line("book progress to remove", o.places);
    line("play history to remove", o.history);
    line("lyrics to remove", o.lyrics);
    line("artist photos to remove", o.photos);
    line("own lyrics and photos to remove", o.chosen);
    line("own lyrics and photos to replace", o.chosen_new);
    line("lyrics to replace", o.lyrics_new);
    line("album covers to replace", o.covers_new);
    line("artist photos to replace", o.photos_new);
    line("song order to change", o.order_new);
    line("lyrics offset to change", o.offsets_new);
    line("book progress to change", o.places_new);
    line("eq presets to change", o.presets);
    line("eq to change", o.eq);
    line("settings to change", o.settings);
    if (o.more)
        out.push_back({SettingsPage::Key::None, EqField::Type, "more changes follow", "", "", true});
    item("apply", kGoApply);
    if (sync_v_.mode != SyncMode::Primary)
        item("keep mine", kGoKeep);
    item("later", kGoLater);
    return out;
}

std::vector<App::RowItem> App::sync_differ() const
{
    std::vector<RowItem> out;
    const SyncMemberView* m = sync_member(sync_key_);
    if (!m || !m->differ.gen)
        return out;
    const std::string gen = std::to_string(m->differ.gen);
    for (const std::string& name : m->differ.names)
        out.push_back({SettingsPage::Key::None, EqField::Type, base_of(name), "", name, true, true});
    out.push_back({SettingsPage::Key::None, EqField::Type, "replace on this player", "", kGoTheirs, false, false, gen});
    out.push_back({SettingsPage::Key::None, EqField::Type, row_upper("replace on ") + m->name, "", kGoMine, false, true,
                   gen});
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
            line("paired players can't be read");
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
    case SyncSheet::Changes:
        return sync_changes();
    case SyncSheet::Differ:
        return sync_differ();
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
    case K::SyncDiffer:
        return sync_offers(true) != nullptr;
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
    if (k == K::SyncNow && sync_offers(false))
        open_sync_sheet(SyncSheet::Changes, now);
    else if (k == K::SyncNow && sync_goes())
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
    const SyncMemberView* m = sync_named() ? sync_member(sync_key_) : nullptr;
    sheet_.title = m ? m->name : sync_page_.focus_title();
}

void App::open_sync_sheet(SyncSheet s, int64_t now)
{
    sheet_ = SheetTarget{};
    sheet_.row_key = sync_page_.focus_key();
    if (s == SyncSheet::Changes || s == SyncSheet::Differ)
        if (const SyncMemberView* m = sync_offers(s == SyncSheet::Differ))
            sync_key_ = m->key;
    if (s == SyncSheet::Differ)
        sync_differ_ = sync_key_;
    sync_titled(s);
    std::vector<RowItem> items = sync_items();
    if (items.empty()) {
        sheet_ = SheetTarget{};
        return;
    }
    int m = sync_mark();
    begin_rows(m >= 0 ? items[(size_t)m] : s == SyncSheet::Changes ? items.back() : RowItem{}, now);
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

void App::sync_pick(SyncAct act, const RowItem& it)
{
    SyncOrder c;
    c.act = act;
    c.key = sync_key_;
    c.pair = strtoul(it.sub.c_str(), nullptr, 10);
    sync_send_->order(std::move(c));
}

void App::sync_accept(const RowItem& it, int64_t now)
{
    SyncSheet s = sheet_.sync;
    if (s == SyncSheet::Changes || s == SyncSheet::Differ) {
        const RowItem picked = it;
        close_row_sheet(false, now);
        if (picked.path == kGoLater)
            sync_later_ = sync_key_;
        else
            sync_pick(picked.path == kGoApply    ? SyncAct::Take
                      : picked.path == kGoKeep   ? SyncAct::Keep
                      : picked.path == kGoTheirs ? SyncAct::UseTheirs
                                                 : SyncAct::SendMine,
                      picked);
        return;
    }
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
    if (same && !(s == SyncSheet::Mode && it.path == kSyncPaths[1]))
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
        if (it.path == kSyncPaths[1] && sync_v_.own.removes)
            toast_.show(now, kSyncModes[1], "removed on one, removed on all");
        else if (it.path == kSyncPaths[1])
            sync_say(std::string("mode: ") + kSyncModes[1], now);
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
        sync_say(sync_v_.serving ? "busy, try again" : "no wi-fi", now);
        return;
    }
    sync_no_ = false;
    sync_order(SyncAct::Pair, ip);
}

void App::sync_ask(SyncDialog d, int64_t now)
{
    std::string title, who, lead, sub;
    bool named = false;
    switch (d) {
    case SyncDialog::Pair: {
        char b[16];
        snprintf(b, sizeof b, "%03u %03u", sync_digits_ / 1000 % 1000, sync_digits_ % 1000);
        title = "pair with ";
        who = sync_pair_name();
        lead = b;
        sub = "only if the codes match";
        break;
    }
    case SyncDialog::Forget: {
        const SyncMemberView* m = sync_member(sync_key_);
        if (!m)
            return;
        title = "forget ";
        who = m->name;
        break;
    }
    case SyncDialog::Leave: {
        size_t n = sync_others();
        title = "unpair this player?";
        if (n)
            lead = "songs stay on all players";
        break;
    }
    case SyncDialog::Copy:
        title = "make others match this player?";
        for (const SyncMemberView& m : sync_v_.members)
            if (!m.me)
                lead += (lead.empty() ? "" : ", ") + m.name;
        sub = lead.empty() ? "" : "what is not on this player is removed on the others";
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
    const std::string all = who.empty() ? title : title + who + "?";
    const bool leads = !lead.empty();
    std::vector<std::string> items = {kYes, kNo}, subs;
    if (leads)
        items.insert(items.begin(), lead);
    if (!sub.empty())
        subs.push_back(sub);
    open_dialog(DialogKind::SyncAsk, all.c_str(), std::move(items), leads ? 2 : 1, now, leads, std::move(subs),
                !who.empty());
    ask_.named = named;
    if constexpr (board::kStyleUi)
        if (!who.empty())
            ask_.title = style::cased(title) + who + "?";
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

void App::sync_reply(bool yes, bool busy)
{
    sync_no_ = !yes;
    SyncOrder c;
    c.act = SyncAct::Answer;
    c.pair = sync_pair_id_;
    c.digits = sync_digits_;
    c.on = yes;
    c.busy = busy;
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
    const bool page = sync_open() && prefs().wifi_radio;
    const bool web = sync_web_ && sync_in_ && web_open() && link_sync_web();
    s.open = sync_send_ && !storage_ && (page || web || sync_till_ >= 0);
    if (!s.open)
        return s;
    s.page = page;
    s.visible = page && at_top(PageId::Sync) && (over_ == Over::None || over_closing_ || sync_over());
    s.front = page && at_top(PageId::Sync);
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
    if (s.ready && s.keys.empty() && s.net.empty())
        sync_in_ = s.grouped;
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
        sync_say("changes not saved", now);
    if (s.lost && !was.lost)
        sync_say("no longer paired", now);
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

bool App::link_sync_copies() const
{
    return std::any_of(sync_v_.members.begin(), sync_v_.members.end(), [](const SyncMemberView& m) {
        return m.phase == SyncPhase::Taking || m.phase == SyncPhase::Giving;
    });
}

LinkSyncView App::link_sync() const
{
    namespace md = proto::val::SYNC_MODE;
    LinkSyncView o;
    const SyncView& v = sync_v_;
    o.grouped = v.grouped;
    o.goes = sync_goes();
    o.removes = v.own.removes;
    o.mode = v.mode == SyncMode::Fill ? md::fill : v.mode == SyncMode::Sync ? md::same : md::match;
    o.now = sync_in_ ? sync_now_word(true) : "not paired";
    o.no = v.unsaved ? "changes not saved" : no_word(v.no);
    o.no_rev = v.no_gen | (uint32_t)v.unsaved << 31;
    o.from = sync_source();
    for (const SyncMemberView& m : v.members) {
        const SyncCounts& c = m.mine;
        o.differ += m.differ.count;
        o.held = o.held || (!m.me && m.linked && m.counted &&
                            (c.songs_lost() || c.marks_remove || c.fetched_remove));
    }
    if (!v.grouped)
        return o;
    for (RowItem& r : sync_info(true)) {
        for (const SyncMemberView& m : v.members)
            if (!m.me && !m.linked && m.seen > 0 && key_text(m.key) == r.path)
                r.value += ", last seen " + sync_date(m.seen);
        o.lines.push_back({std::move(r.title), std::move(r.value)});
    }
    for (const KindRow& k : kSyncKinds) {
        const std::string key = std::string("kind:") + k.word;
        o.kinds.push_back({key, k.title, !sync_kind_out(key)});
    }
    return o;
}

void App::link_sync_watch(bool on) { sync_web_ = on || (sync_web_ && web_open() && link_sync_copies()); }

LinkResult App::link_sync_go()
{
    if (!sync_send_)
        return LinkResult(proto::err::off);
    if (!sync_goes())
        return LinkResult(proto::err::busy);
    sync_order(SyncAct::Now);
    return LinkResult();
}

LinkResult App::link_sync_cfg(const LinkBody& b)
{
    namespace md = proto::val::SYNC_MODE;
    if (!sync_send_)
        return LinkResult(proto::err::off);
    if (!sync_v_.ready || !sync_v_.grouped)
        return LinkResult(proto::err::busy, "try again");
    const uint64_t mode = b.u("mode", md::fill), was = b.u("was", md::match + 1);
    if (mode == md::match)
        return LinkResult(proto::err::refused);
    if (mode > md::match || (b.has("mode") && was > md::match))
        return LinkResult(proto::err::badValue);
    const uint64_t shown = sync_v_.mode == SyncMode::Fill   ? md::fill
                           : sync_v_.mode == SyncMode::Sync ? md::same
                                                            : md::match;
    if (b.has("mode") && was != shown)
        return LinkResult(proto::err::staleRev, "mode changed");
    if (b.has("mode") && shown == md::match)
        return LinkResult(proto::err::refused, "mode changed");
    SyncOrder c;
    std::vector<std::string> all;
    c.act = SyncAct::Set;
    for (bool on : {true, false})
        for (const LinkField* f : b.all(on ? "add" : "drop")) {
            if (std::find(all.begin(), all.end(), f->s) != all.end() ||
                std::none_of(std::begin(kSyncKinds), std::end(kSyncKinds),
                             [f](const KindRow& r) { return f->s == std::string("kind:") + r.word; }))
                return LinkResult(proto::err::badValue);
            all.push_back(f->s);
            if (sync_kind_out(f->s) == on)
                (on ? c.backs : c.outs).push_back(f->s);
        }
    c.has_mode = b.has("mode") && mode != shown;
    c.mode = mode == md::same ? SyncMode::Sync : SyncMode::Fill;
    c.on = b.u("removes") != 0;
    c.has_removes = b.has("removes") && c.on != sync_v_.own.removes;
    if (c.has_mode || c.has_removes || !c.outs.empty() || !c.backs.empty())
        sync_send_->order(std::move(c));
    return LinkResult();
}

bool App::sync_radio() const
{
    return sync_till_ >= 0 && sync_radio_ && prefs().bt_radio && !prefs().airplane;
}

bool App::sync_date_off() const
{
    return sync_v_.ahead || std::any_of(sync_v_.members.begin(), sync_v_.members.end(), [](const SyncMemberView& m) {
               return m.linked && m.clash == SyncClash::Mine;
           });
}

bool App::sync_others_rest() const
{
    return sync_v_.waits.empty() &&
           std::none_of(sync_v_.members.begin(), sync_v_.members.end(), [](const SyncMemberView& m) {
               return !m.me && m.linked && m.clash == SyncClash::None &&
                      (compares(m) || m.phase == SyncPhase::Taking || m.phase == SyncPhase::Giving || !m.waits.empty());
           });
}

LinkResult App::link_sync_window(bool on, const std::string& phone, int64_t now)
{
    if (!on) {
        if (sync_till_ >= 0)
            sync_window_end(proto::val::SYNC_WINDOW::done);
        return LinkResult();
    }
    if (!sync_send_)
        return LinkResult(proto::err::off);
    if (sync_till_ >= 0)
        return LinkResult();
    if (!sync_in_)
        return LinkResult(proto::err::off, "not paired");
    if (!wifi_send_ || wifi_page_.model().saved_count <= 0)
        return LinkResult(proto::err::offline, "no wi-fi network saved");
    if (dap_audible())
        return LinkResult(proto::err::busy, "playing");
    if (page_low())
        return LinkResult(proto::err::busy, "battery low");
    if (storage_ || (sys_ && sys_->formatting()) || prefs().airplane || !prefs().bt_radio)
        return LinkResult(proto::err::busy, "sync could not start");
    if (link_sync_paused())
        return LinkResult(proto::err::busy, "try again in a few minutes");
    sync_till_ = boot_now() + kSyncWindowMs;
    sync_calm_ = -1;
    sync_radio_ = !prefs().wifi_radio;
    log_event("funeos: device sync started from the phone, wi-fi switch %s\n", sync_radio_ ? "off" : "on");
    sync_say("sync started from " + (phone.empty() ? std::string("the phone") : phone), now);
    post_wifi_block();
    return LinkResult();
}

bool App::sync_done() const
{
    const SyncStat s = sync_stat();
    size_t free = 0, done = 0;
    for (const SyncMemberView& m : sync_v_.members)
        if (!m.me && m.linked && m.clash == SyncClash::None) {
            free++;
            done += m.phase == SyncPhase::Counted || m.phase == SyncPhase::Same;
        }
    return s == SyncStat::Counts || (s == SyncStat::Clash && sync_others_rest() && free && done == free);
}

void App::sync_window_end(uint8_t state)
{
    namespace w = proto::val::SYNC_WINDOW;
    if (state == w::done && !sync_done())
        state = w::stopped;
    sync_till_ = sync_calm_ = -1;
    sync_radio_ = false;
    sync_rest_ = boot_now() + kSyncWindowMs;
    sync_end_ = state;
    log_event("funeos: device sync from the phone ended, state %u\n", state);
    post_wifi_block();
}

void App::sync_window_tick(int64_t now)
{
    namespace w = proto::val::SYNC_WINDOW;
    if (sync_till_ < 0)
        return;
    const SyncStat s = sync_stat();
    const bool rest = s == SyncStat::Counts || s == SyncStat::Alone ||
                      (s == SyncStat::Clash && sync_others_rest());
    sync_calm_ = !rest ? -1 : sync_calm_ < 0 ? now : sync_calm_;
    sync_radio_ = sync_radio_ && !prefs().wifi_radio;
    const bool calm = rest && now - sync_calm_ >= kSyncCalmMs &&
                      boot_now() >= sync_till_ - kSyncWindowMs + kSyncOpenMs;
    const bool ended = (!prefs().wifi_radio && !sync_radio()) || prefs().airplane || !prefs().bt_radio;
    const bool cut = storage_ || page_low() || (sys_ && sys_->formatting()) ||
                     (board::kRadioNoCoex && dap_audible()) || sync_date_off() || s == SyncStat::Unread ||
                     s == SyncStat::Newer || (s == SyncStat::Failed && sync_v_.members.empty());
    if (calm || cut || ended || boot_now() >= sync_till_)
        sync_window_end(!cut && (ended || sync_done()) ? w::done : w::failed);
}

uint8_t App::link_sync_run() const
{
    namespace w = proto::val::SYNC_WINDOW;
    if (!sync_send_ || !sync_in_)
        return w::none;
    if (!sync_v_.keys.empty())
        return w::failed;
    if (sync_till_ < 0)
        return boot_now() < sync_rest_ ? sync_end_ : w::ready;
    switch (sync_stat()) {
    case SyncStat::Starting:
        return w::starting;
    case SyncStat::NoNetwork:
        return w::noWifi;
    case SyncStat::Away:
        return w::searching;
    case SyncStat::Waits:
        return w::waiting;
    case SyncStat::Failed:
    case SyncStat::Unread:
    case SyncStat::Newer:
        return w::failed;
    case SyncStat::Clash:
        return sync_date_off() ? w::failed : w::running;
    default:
        return w::running;
    }
}

uint32_t App::link_sync_left() const
{
    const int64_t at = sync_till_ >= 0 ? sync_till_ : sync_rest_, now = boot_now();
    return at > now ? (uint32_t)((at - now + 999) / 1000) : 0;
}

void App::sync_tick(int64_t now)
{
    sync_window_tick(now);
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
            sync_reply(false, true);
            sync_say("could not pair", now);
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
            r.value = !l.mixed               ? l.value
                      : l.key == K::SyncNow ? sync_busy_ + " is busy"
                                            : style::cased("match ") + sync_source();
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

#else

std::vector<App::RowItem> App::sync_items() const { return {}; }

int App::sync_mark() const { return -1; }

bool App::link_sync_copies() const { return false; }

void App::sync_rows() {}

void App::sync_act(LedPage::Act, int64_t) {}

bool App::sync_hold(int64_t) { return false; }

void App::sync_turn(SyncSheet, int64_t) {}

void App::sync_accept(const RowItem&, int64_t) {}

void App::sync_typed(const std::string&, int64_t) {}

void App::sync_answer(bool) {}

bool App::sync_pair_up() const { return false; }

SyncServe App::sync_want() const { return {}; }

void App::set_sync_view(SyncView, int64_t) {}

void App::sync_open_page(int64_t) {}

LinkSyncView App::link_sync() const
{
    LinkSyncView o;
    o.mode = proto::val::SYNC_MODE::fill;
    o.now = "not paired";
    return o;
}

void App::link_sync_watch(bool) {}

LinkResult App::link_sync_go() { return LinkResult(proto::err::off); }

LinkResult App::link_sync_cfg(const LinkBody&) { return LinkResult(proto::err::off); }

LinkResult App::link_sync_window(bool on, const std::string&, int64_t)
{
    return on ? LinkResult(proto::err::off) : LinkResult();
}

bool App::sync_radio() const { return false; }

void App::sync_window_end(uint8_t) {}

uint8_t App::link_sync_run() const { return proto::val::SYNC_WINDOW::none; }

uint32_t App::link_sync_left() const { return 0; }

void App::sync_tick(int64_t) {}

void App::style_sync_rows(style::SetModel&) const {}

#endif

}
