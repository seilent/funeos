#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <iterator>
#include <set>

#include "../board/board.h"
#include "../core/ifaces.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/persist.h"
#include "../lib/util.h"
#include "../sys/wall.h"
#include "app.h"
#include "datatable.h"
#include "rowdesc.h"
#include "webmodel.h"

namespace fd {

namespace {

const std::vector<std::string> kImportKeys = {"eqHeadphones",     "eqBluetooth",         "eqModeHeadphones",
                                              "eqModeBluetooth",  "eqGraphicHeadphones", "eqGraphicBluetooth",
                                              "btCodec",          "btCodecHeadphones",   "powerOnScale",
                                              "screenOffKeys",    "inlineRemote",        "saverMode",
                                              "saverSeconds",     "ledIdle",             "ledUpTo48k",
                                              "ledUpTo192k",      "ledHigher",           "ledDsd",
                                              "ledSbc",           "ledAacAptx",          "ledLdac",
                                              "ledPhone",         "ledUsbAudio",         "ledCharging",
                                              "ledIdleLevel",     "ledUpTo48kLevel",     "ledUpTo192kLevel",
                                              "ledHigherLevel",   "ledDsdLevel",         "ledSbcLevel",
                                              "ledAacAptxLevel",  "ledLdacLevel",        "ledPhoneLevel",
                                              "ledUsbAudioLevel", "ledChargingLevel",    "uiStyle",
                                              "colorScheme",      "btHybrid",            "holdSet",
                                              "holdModes",        "accentKeys",          "dynamicColor",
                                              "nothingPicture",   "nothingText",         "nothingSubtext",
                                              "pullTiles",        "pullIcons",           "wb",
                                              "onlineLyrics",     "onlinePhotos",        "minorUpdates",
                                              "btReceiver",       "listenStats",         "powerOnLevel",
                                              "kasumi"};
const char* const kImportMarks[] = {"volumeLaw",          "output",            "dre",             "lyricsMode",
                                    "saverDelay",         "saverLyrics",       "saverDrift",      "saverLyricsForm",
                                    "saverLyricsDefault", "backgroundDefault", "whenIdleDefault", "usbPromptDefault",
                                    "autoUpdateNotice",   "usbDebug",          "setupDone"};
#ifndef FD_ALSA
const char* const kImportOwn[] = {"usbMode",       "jackDetect",    "btAudio",    "btRole",       "eqOnHeadphones",
                                  "eqOnBluetooth", "powerOnVolume", "background", "digitalFilter"};
#endif

std::string folded(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return s;
}

bool listed(const char* const* keys, size_t n, const std::string& k)
{
    return std::any_of(keys, keys + n, [&](const char* x) { return k == x; });
}

bool board_key(const std::string& k)
{
    const DataKey* d = data_key(k);
    return d && d->board;
}

bool loud_key(const std::string& k)
{
    const DataKey* d = data_key(k);
    return d && d->loud;
}

std::string stem(const std::string& path)
{
    std::string n = base_of(path);
    size_t dot = n.rfind('.');
    return dot == std::string::npos ? n : n.substr(0, dot);
}

std::string backup_rel(const std::string& key, bool graphic)
{
    std::string dir = dir_of(key), want = graphic ? "/eq/graphic" : "/eq";
    if (dir.size() < want.size() || dir.compare(dir.size() - want.size(), want.size(), want) != 0)
        return "";
    return (graphic ? "eq/graphic/" : "eq/") + eq_export_base(stem(key)) + (graphic ? ".ini" : ".txt");
}

std::vector<std::pair<std::string, std::string>> backup_lines(const std::string& text)
{
    std::vector<std::pair<std::string, std::string>> out;
    size_t at = 0;
    while (at < text.size()) {
        size_t nl = text.find('\n', at);
        std::string line = text.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        at = nl == std::string::npos ? text.size() : nl + 1;
        size_t eq = line.find('=');
        if (eq != std::string::npos)
            out.push_back({trim(std::string_view(line).substr(0, eq)), trim(std::string_view(line).substr(eq + 1))});
    }
    return out;
}

bool louder_balance(const std::string& was, const std::string& to)
{
    int a = atoi(was.c_str()), b = atoi(to.c_str());
    return a != 0 && (b == 0 || (a < 0) != (b < 0) || std::abs(b) < std::abs(a));
}

fa::EqProfile combined(const EqProfileI* corr, const EqProfileI* user)
{
    fa::EqProfile c, u, out;
    if (corr)
        c = eq_to(*corr);
    if (user)
        u = eq_to(*user);
    fa::combine_eq(corr ? &c : nullptr, user ? &u : nullptr, out);
    return out;
}

bool eq_louder(const EqProfileI* to_c, const EqProfileI* to_u, const EqProfileI* was_c, const EqProfileI* was_u)
{
    fa::EqProfile a = combined(to_c, to_u), b = combined(was_c, was_u);
    return fa::eq_louder(to_c || to_u ? &a : nullptr, was_c || was_u ? &b : nullptr, 0.01);
}

}

void App::export_settings(int64_t now)
{
    if (!persist_ || backup_seq_ || !card_writable(now))
        return;
    PersistFiles files;
    auto add = [&](const std::string& rel, const std::string& text) {
        files.push_back({rel, std::vector<uint8_t>(text.begin(), text.end())});
    };
    int64_t seq = 1;
    for (const EqBackup& b : eqs_.backups())
        seq = std::max(seq, b.seq + 1);
    add("backup.ini", "format=" + std::to_string(kBackupFormat) + "\nversion=" + version_ + "\nboard=" + board::kName +
                          "\nseq=" + std::to_string(seq) + "\nsaverLyricsForm=words\n");
    for (int o = 0; o < kEqOutputs; o++) {
        add(std::string("eq-") + eq_output_key(o) + ".ini", eq_custom_text(eqs_.custom(o)));
        add(std::string("eq-graphic-") + eq_output_key(o) + ".ini", eq_graphic_text(eqs_.snapshot(o).gains));
    }
    std::vector<std::pair<std::string, EqEar>> ears = eqs_.ear_entries();
    for (const auto& [name, e] : ears) {
        bool id = name != eq_output_key(0) && name != eq_output_key(1);
        add(id ? "eq-ear/" + name + ".ini" : "eq-ear-" + name + ".ini", eq_custom_text(e.custom));
        add(id ? "eq-ear/" + name + "-graphic.ini" : "eq-graphic-ear-" + name + ".ini", eq_graphic_text(e.gains));
    }
    std::set<std::string> taken;
    std::map<std::string, std::string> rels;
    auto place = [&](const std::string& path, bool graphic, const std::string& text) {
        std::string rel = backup_rel(path, graphic);
        if (rel.empty())
            return;
        std::string base = rel.substr(0, rel.size() - 4), ext = rel.substr(rel.size() - 4);
        for (int n = 2; !taken.insert(folded(rel)).second; n++)
            rel = base + " " + std::to_string(n) + ext;
        rels[path] = rel;
        add(rel, text);
    };
    for (const EqSource& s : eqs_.sources())
        place(s.path, false, eq_autoeq_text(s.profile));
    for (const EqGraphicSource& g : eqs_.graphics())
        place(g.path, true, eq_graphic_text(g.gains));
    Prefs saved = base_prefs();
    for (std::string* k : {&saved.eq[0], &saved.eq[1], &saved.eq_preset[0], &saved.eq_preset[1]}) {
        auto it = rels.find(*k);
        if (it != rels.end())
            *k = dir_of(*k) + "/" + base_of(it->second);
    }
    add("settings.ini", prefs_backup_text(saved).s);
    for (auto& kv : ears)
        for (std::string* k : {&kv.second.key, &kv.second.preset}) {
            auto it = rels.find(*k);
            if (it != rels.end())
                *k = dir_of(*k) + "/" + base_of(it->second);
        }
    add("eqear.ini", eq_ear_text(ears));
    std::tm w = wall_tm(wall_ ? wall_() : (int64_t)time(nullptr));
    char name[64];
    if (w.tm_year + 1900 >= 2025)
        snprintf(name, sizeof name, "fune %04d-%02d-%02d %02d%02d", w.tm_year + 1900, w.tm_mon + 1, w.tm_mday, w.tm_hour,
                 w.tm_min);
    else
        snprintf(name, sizeof name, "fune backup %lld", (long long)seq);
    backup_seq_ = persist_->write_dir(root_ + "/Backup", name, std::move(files));
}

bool App::logs_in_web() const { return kWebUi && web_send_ && sys_ && sys_->logs_web(); }

std::string App::logs_way(const std::string& why) const
{
    if (why.empty() || !logs_in_web())
        return why;
    if (prefs().wifi_radio || web_usb_on())
        return why + ", get them in WEB UI";
    if (!board::kHasWifi)
        return "get them in WEB UI, over USB";
    if (!board::kUsbWeb && ov_.has(PKey::WifiRadio))
        return why;
    return board::kUsbWeb ? "get them in WEB UI, over Wi-Fi or USB" : "turn on Wi-Fi and get them in WEB UI";
}

std::string App::logs_card() const
{
    if (!sys_ || storage_)
        return std::string();
    if (card_why() == CardWhy::Unfinished)
        return "card not ready";
    bool bad = card_why() == CardWhy::Error && !sys_->card_ejected() && card_foreign().empty();
    return bad ? "card has errors" : card_status();
}

void App::copy_logs(int64_t now)
{
    if (!sys_)
        return;
    std::string why = logs_card();
    bool area = !why.empty() && sys_->logs_area();
    if (!why.empty() && !area && logs_in_web()) {
        toast_.show(now, "logs not copied", logs_way(why));
        return;
    }
    if (!area && !card_writable(now))
        return;
    if (!sys_->logs_copy())
        toast_.show(now, "logs not copied", sys_->card_unchecked() ? "card not checked" : "try again in a minute");
}

void App::logs_done(const LogsDone& d, int64_t now)
{
    if (d.rc == 0) {
        toast_.show(now, "logs copied",
                    d.area ? "in funeos-logs on the internal storage" : "in funeos-logs on the card");
        return;
    }
    if (d.want)
        return;
    const std::string& l = d.line;
    auto has = [&](const char* x) { return l.find(x) != std::string::npos; };
    auto head = [&](const char* x) { return l.rfind(x, 0) == 0; };
    bool ro = logs_card_ro(l);
    toast_.show(now, "logs not copied",
                head("data dir busy") || head("card writer lock held by") ? "try again in a minute"
                : logs_card_full(l)                                        ? logs_way("card full")
                : head("area free ") && has(", the logs need ")            ? "internal storage low"
                : !d.card                                                  ? logs_way(logs_card())
                : ro && sys_ && sys_->card_checking()                      ? "checking the card"
                : ro && sys_ && (sys_->card_returning() || sys_->card_rw()) ? "try again in a minute"
                : ro && logs_in_web() && sys_->card_errors()               ? logs_way("card has errors")
                : ro && logs_in_web()                                      ? logs_way("card read only")
                : ro && sys_ && sys_->card_ro_check()                      ? "check card in settings"
                : ro && sys_ && sys_->card_errors()                        ? "repair the card on a computer"
                : ro                                                       ? "card read only"
                                                                           : "");
}

void App::open_backup_sheet(int64_t now)
{
    if (!page_settled() || over_ != Over::None || eqs_.backups().empty())
        return;
    sheet_ = SheetTarget{};
    sheet_.backups = true;
    sheet_.title = "import settings";
    begin_rows({}, now);
}

bool App::import_bt_linked() const
{
    return std::any_of(bt_.devices.begin(), bt_.devices.end(), [](const BtDevice& d) { return d.connected; });
}

bool App::import_bt_free() const
{
    return bt_present_ && prefs().bt_radio && bt_.up && !bt_.switching && !bt_.stopped && !held(PageId::Bt) &&
           !dac_held() && !import_bt_linked();
}

bool App::import_lacks(const std::string& k, const std::string& v) const
{
    return (k == "bootLogo" && ((v == "picture" && !board::kBootLogo) || (v == "original" && !board::kBootLogoOwn))) ||
           (k == "usbMode" && ((v == "mtp" && !board::mtp()) || (v == "web" && !usb_web_listed()))) ||
           (k == "outputPriority" && v == "newest" && !jack_reads_) ||
           (k == "navButton" && v == "bt" && !board::kBtCleared);
}

#ifndef FD_ALSA
std::string App::import_lost() const
{
    std::string out;
    std::vector<std::string> rows = import_rows();
    for (const auto& kv : ini_map(prefs_backup_text(Prefs{}).s)) {
        const std::string& k = kv.first;
        bool named = listed(kImportMarks, std::size(kImportMarks), k) || listed(kImportOwn, std::size(kImportOwn), k) ||
                     data_key_is(k, DataTag::Secret) ||
                     std::find(kImportKeys.begin(), kImportKeys.end(), k) != kImportKeys.end() ||
                     std::find(rows.begin(), rows.end(), k) != rows.end();
        if (!named)
            out += (out.empty() ? "" : " ") + k;
    }
    return out;
}
#endif

void App::apply_backup(const EqBackupRead& b, int64_t now)
{
    if (b.held) {
        toast_.show(now, kCardUnavailable, "");
        return;
    }
    auto file = [&](const std::string& rel) {
        auto it = b.files.find(rel);
        return it == b.files.end() ? std::string() : it->second;
    };
    std::map<std::string, std::string> head = ini_map(file("backup.ini"));
    if (head["format"] != std::to_string(kBackupFormat) || !b.files.count("settings.ini")) {
        toast_.show(now, "import failed", "backup unreadable");
        return;
    }
    bool same = head["board"] == board::kName;
    struct Preset {
        std::string rel, name, path;
        bool graphic = false, skip = false;
        EqProfileI profile;
        int gains[fa::kEqStageBands] = {};
    };
    std::vector<Preset> presets;
    for (const auto& f : b.files) {
        Preset q;
        q.rel = f.first;
        q.graphic = f.first.compare(0, 11, "eq/graphic/") == 0;
        if (q.graphic) {
            if (!eq_parse_graphic(f.second, q.gains))
                continue;
            q.name = stem(f.first);
        } else if (f.first.compare(0, 3, "eq/") == 0) {
            fa::EqProfile e;
            if (!fa::parse_autoeq(f.second, e, nullptr))
                continue;
            q.profile = eq_from(e);
            q.name = eq_source_name(f.first);
        } else {
            continue;
        }
        q.path = eqs_.find_equal(q.graphic, q.profile, q.gains);
        presets.push_back(q);
    }
    std::map<std::string, std::string> moved;
    for (const Preset& q : presets)
        moved[q.rel] = q.path;
    auto remap = [&](const std::string& v, bool graphic, bool plan) {
        if (v == "off" || v == "custom" || (graphic && v == "flat"))
            return v;
        if (plan)
            return std::string("off");
        auto it = moved.find(backup_rel(v, graphic));
        return it == moved.end() || it->second.empty() ? std::string("off") : it->second;
    };
    Prefs cur = prefs();
    std::map<std::string, std::string> known = ini_map(prefs_text(cur).s);
    std::map<std::string, std::string> own = ini_map(prefs_backup_text(cur).s);
    for (const char* k : {"usbMode", "pullTiles", "pullIcons", "powerOnScale"})
        known[k] = own[k];
    std::vector<std::pair<std::string, std::string>> lines;
    std::string role_to, rx_to;
    bool stayed = false;
    std::vector<std::string> stays, left;
    auto stay = [&](const std::string& k) {
        stayed = true;
        if (std::find(stays.begin(), stays.end(), k) == stays.end())
            stays.push_back(k);
    };
    int on_line[kEqOutputs] = {-1, -1};
    std::vector<std::pair<std::string, std::string>> settings = backup_lines(file("settings.ini"));
    bool marked = false, idle_marked = false;
    PrefsRead style_read;
    std::string style_line;
    for (auto& kv : settings)
        if (same && kv.first == "uiStyle")
            style_line = "uiStyle=" + kv.second + "\n";
    Prefs styled = parse_prefs(WireText{prefs_text(cur).s + style_line}, &style_read);
    fit_style(styled, style_faces_, style_read);
    bool rail_to = styled.ui_style != style::UiStyle::Base, into_rail = rail_to && !style_on();
    bool style_stays = into_rail && known["btReceiver"] == "on" && import_bt_linked();
    if (style_stays)
        rail_to = into_rail = false;
    for (auto& kv : settings)
        if (kv.first == "backgroundDefault")
            marked = kv.second == "black";
        else if (kv.first == "whenIdleDefault")
            idle_marked = kv.second == "sleep";
    for (auto& kv : settings) {
        const std::string& k = kv.first;
        if (k == "companion") {
            if (known.count(k) && known[k] != kv.second)
                stay(k);
            continue;
        }
        if (listed(kImportMarks, std::size(kImportMarks), k) ||
            (k == "saverLyricsScene" && head["saverLyricsForm"] != "words") ||
            (k == "whenIdle" && board::kIdleSleep && !idle_marked) ||
            data_key_is(k, DataTag::Secret) || listed(kRetiredKeys, std::size(kRetiredKeys), k) ||
            (k == "swapTrackKeys" && board::kFourthKey) || (k == "digitalFilter" && board::kFilterStage))
            continue;
        if (board::kBackgroundRow && k == "background" && kv.second == "gray" && !marked) {
            if (known[k] != kv.second)
                stay(k);
            continue;
        }
        if (k == "eqOnHeadphones" || k == "eqOnBluetooth") {
            if (kv.second == "on" || kv.second == "off")
                on_line[k == "eqOnBluetooth"] = kv.second == "on" ? 1 : 0;
            continue;
        }
        if (!known.count(k)) {
            left.push_back(k);
            continue;
        }
        bool led_ok = true;
        int8_t pick = -1;
        LedLevel level = LedLevel::High;
        for (int i = 0; i < kLedSlots; i++)
            if (k == led_slot_key((LedSlot)i))
                led_ok = led_pick_of((LedSlot)i, kv.second, pick);
            else if (k == led_slot_level_key((LedSlot)i))
                led_ok = led_level_of(kv.second, level);
        if (!led_ok) {
            if (same)
                stay(k);
            else
                left.push_back(k);
            continue;
        }
        if (k == "chargeSpeed" && kv.second == "normal")
            kv.second = std::to_string(board::kChargeFastMa);
        if (k == "bootLogo" && kv.second == "stock")
            kv.second = "fune";
        bool differs = known[k] != kv.second;
        if ((!same && board_key(k)) || import_lacks(k, kv.second)) {
            if (differs && k != "powerOnLevel")
                left.push_back(k);
            continue;
        }
        bool keep = false;
        keep = keep || ((loud_key(k) || k == "usbMode") && differs);
        bool role = k == "btRole", receiver = k == "btReceiver", rail = receiver && style_on();
        keep = keep || (role && differs && (style_on() || rail_to || !import_bt_free()));
        keep = keep || (rail && differs && !import_bt_free());
        keep = keep || (receiver && differs && into_rail && kv.second == "on" && import_bt_linked());
        keep = keep || (k == "uiStyle" && differs && style_stays);
        keep = keep || (k == "stereoWidth" && differs && known[k] != "off");
        keep = keep || (k == "chargeLimit" && differs && kv.second != board::kChargeLimitPref);
        keep = keep || (k == "chargeSpeed" && differs && kv.second != std::to_string(board::kChargeSlowMa));
        keep = keep || (k == "balance" && differs && louder_balance(known[k], kv.second));
        if (keep) {
            if (differs)
                stay(k);
            continue;
        }
        if (k == "usbMode")
            continue;
        if (role || rail) {
            (role ? role_to : rx_to) = differs ? kv.second : std::string();
            continue;
        }
        if (k == "bootLogo" && kv.second == "original" && !own_logo_there()) {
            stay(k);
            continue;
        }
        if (k == "bootLogo" && kv.second == "picture" && known[k] != "picture") {
            stay(k);
            continue;
        }
        if (k == "playThrough" && kv.second == "playlist" && known[k] != "playlist" &&
            !(marks_ && !marks_->through().empty())) {
            stay(k);
            continue;
        }
        lines.push_back(kv);
    }
    std::map<std::string, std::string> line(lines.begin(), lines.end());
    auto backup_preset = [&](const std::string& v, bool graphic) -> const Preset* {
        std::string rel = backup_rel(v, graphic);
        for (const Preset& q : presets)
            if (q.rel == rel)
                return &q;
        return nullptr;
    };
    std::map<std::string, EqEar> ear_lines;
    std::set<std::string> ear_keep;
    std::string heard_line[kEqOutputs];
    EqProfileI new_user[kEqOutputs];
    bool new_user_on[kEqOutputs] = {false, false};
    for (auto& kv : eq_parse_ear(file("eqear.ini")))
        ear_lines[kv.first] = kv.second;
    auto ear_files = [&](const std::string& name, EqEar& e) {
        bool id = name != eq_output_key(0) && name != eq_output_key(1);
        EqProfileI c;
        if (eq_parse_custom(file(id ? "eq-ear/" + name + ".ini" : "eq-ear-" + name + ".ini"), c))
            e.custom = c;
        else
            e.custom = eq_fresh();
        if (!eq_parse_graphic(file(id ? "eq-ear/" + name + "-graphic.ini" : "eq-graphic-ear-" + name + ".ini"), e.gains))
            std::fill(e.gains, e.gains + fa::kEqStageBands, 0);
    };
    auto ear_resolve = [&](const EqEar& e, const Preset* pk, const Preset* pg, EqProfileI& out) {
        if (e.graphic && pg) {
            out = eq_graphic(pg->gains);
            return true;
        }
        if (!e.graphic && pk) {
            out = pk->profile;
            return true;
        }
        bool by = e.graphic ? e.preset.find('/') != std::string::npos : e.key != "off" && e.key != "custom";
        return !by && eqs_.ear_profile(e, out);
    };
    const char* kKey[kEqOutputs] = {"eqHeadphones", "eqBluetooth"};
    const char* kMode[kEqOutputs] = {"eqModeHeadphones", "eqModeBluetooth"};
    const char* kGraph[kEqOutputs] = {"eqGraphicHeadphones", "eqGraphicBluetooth"};
    bool keep_eq[kEqOutputs] = {false, false};
    EqSnap snaps[kEqOutputs];
    std::set<std::string> used, dropped;
    for (int o = 0; o < kEqOutputs; o++) {
        EqSnap& es = snaps[o];
        es = eqs_.snapshot(o);
        EqProfileI c;
        if (eq_parse_custom(file(std::string("eq-") + eq_output_key(o) + ".ini"), c)) {
            es.custom = c;
            es.origin.clear();
        }
        if (eq_parse_graphic(file(std::string("eq-graphic-") + eq_output_key(o) + ".ini"), es.gains))
            es.gorigin.clear();
        if (line.count(kMode[o]))
            es.graphic = line[kMode[o]] == "graphic";
        bool by_key = line.count(kKey[o]) && line[kKey[o]] != "off" && line[kKey[o]] != "custom";
        bool by_graph = line.count(kGraph[o]) && line[kGraph[o]] != "off" && line[kGraph[o]] != "custom" &&
                        line[kGraph[o]] != "flat";
        if (line.count(kKey[o]))
            es.key = line[kKey[o]];
        if (line.count(kGraph[o]))
            es.preset = line[kGraph[o]];
        const Preset* pk = by_key ? backup_preset(es.key, false) : nullptr;
        const Preset* pg = by_graph ? backup_preset(es.preset, true) : nullptr;
        EqProfileI np;
        bool on;
        if (es.graphic && by_graph) {
            on = pg != nullptr;
            if (pg)
                np = eq_graphic(pg->gains);
        } else if (!es.graphic && by_key) {
            on = pk != nullptr;
            if (pk)
                np = pk->profile;
        } else {
            on = eqs_.snap_profile(es, np);
        }
        if (on_line[o] >= 0)
            es.on = on_line[o] == 1;
        int cs = eq_correction_slot(o);
        EqProfileI cp;
        const EqProfileI* cur_c = eqs_.on(cs) ? eqs_.active(cs) : nullptr;
        const EqProfileI* cur_u = eqs_.on(o) ? eqs_.active(o) : nullptr;
        const EqProfileI* new_c = cur_c;
        const Preset *ck = nullptr, *cg = nullptr;
        std::string heard = eq_output_key(o);
        if (o == 1 && !eqs_.headset().empty()) {
            if (ear_lines.count(eqs_.headset()))
                heard = eqs_.headset();
            else if (eqs_.own(cs))
                heard.clear();
        }
        heard_line[o] = heard;
        if (!heard.empty() && ear_lines.count(heard)) {
            EqEar& e = ear_lines[heard];
            ear_files(heard, e);
            ck = !e.graphic ? backup_preset(e.key, false) : nullptr;
            cg = e.graphic ? backup_preset(e.preset, true) : nullptr;
            new_c = nullptr;
            if (e.on && ear_resolve(e, ck, cg, cp))
                new_c = &cp;
        }
        new_user_on[o] = es.on && on;
        if (new_user_on[o])
            new_user[o] = np;
        keep_eq[o] = eq_louder(new_c, es.on && on ? &np : nullptr, cur_c, cur_u);
        if (keep_eq[o])
            stay(kKey[o]);
        for (const Preset* q : {pk, pg, ck, cg})
            if (q)
                (keep_eq[o] ? dropped : used).insert(q->rel);
    }
    const EqProfileI* bt_user = keep_eq[1] ? (eqs_.on(1) ? eqs_.active(1) : nullptr) : new_user_on[1] ? &new_user[1] : nullptr;
    for (auto& [name, e] : ear_lines) {
        if (name == heard_line[0] || name == heard_line[1])
            continue;
        ear_files(name, e);
        const Preset* ck = !e.graphic ? backup_preset(e.key, false) : nullptr;
        const Preset* cg = e.graphic ? backup_preset(e.preset, true) : nullptr;
        EqProfileI cp, wp;
        EqEar was = eqs_.ear_line(name);
        bool now_on = e.on && ear_resolve(e, ck, cg, cp), was_on = was.on && eqs_.ear_profile(was, wp);
        bool keep = eq_louder(now_on ? &cp : nullptr, bt_user, was_on ? &wp : nullptr, bt_user);
        if (keep)
            ear_keep.insert(name);
        if (keep)
            stay("eqear");
        for (const Preset* q : {ck, cg})
            if (q)
                (keep ? dropped : used).insert(q->rel);
    }
    int fresh[2] = {0, 0};
    for (Preset& q : presets) {
        q.skip = dropped.count(q.rel) && !used.count(q.rel);
        fresh[q.graphic] += q.path.empty() && !q.skip;
    }
    if (fresh[0] > eqs_.preset_room(false) || fresh[1] > eqs_.preset_room(true)) {
        toast_.show(now, "too many presets", "");
        return;
    }
    std::string text;
    for (const auto& kv : lines)
        text += kv.first + "=" + kv.second + "\n";
    std::string law = known.count("volumeLaw") ? "volumeLaw=" + known["volumeLaw"] + "\n" : "";
    Prefs back = parse_prefs(FileText{law + text});
    Prefs got = import_volume(cur, back);
    int max = got.max_volume;
    OutputGain want = line.count("outputGain") ? back.output_gain : cur.output_gain;
    OutputGain gain = std::min(want, cur.output_gain);
    for (const auto& kv : lines)
        if ((kv.first == "maxVolume" && back.max_volume != max) ||
            ((kv.first == "powerOnScale" || kv.first == "powerOnVolume") &&
             back.power_on_level != got.power_on_level) ||
            (kv.first == "outputGain" && want != gain))
            stay(kv.first);
    auto render = [&](bool plan) {
        std::string t;
        for (const auto& kv : lines) {
            const std::string& k = kv.first;
            if (k == "maxVolume" || k == "powerOnVolume" || k == "powerOnScale" || k == "powerOnLevel" ||
                k == "outputGain")
                continue;
            bool para = k == "eqHeadphones" || k == "eqBluetooth", graph = k == "eqGraphicHeadphones" || k == "eqGraphicBluetooth";
            t += k + "=" + (para || graph ? remap(kv.second, graph, plan) : kv.second) + "\n";
        }
        if (same) {
            t += "maxVolume=" + std::to_string(max) + "\npowerOnScale=" + std::to_string(got.power_on_volume) +
                 "\npowerOnLevel=" + std::to_string(got.power_on_level) + "\n";
            if (known.count("outputGain"))
                t += std::string("outputGain=") + gain_word(gain) + "\n";
        }
        return t;
    };
    std::vector<std::string> kept, refused;
    std::string plan = render(true);
    uint8_t r = plan.empty() ? 0 : merge_prefs(plan, kImportKeys, kept, refused, now, false, true);
    log_event("funeos: settings import %s: %zu kept, %zu refused, rc %d\n", b.name.c_str(), kept.size(), refused.size(),
              (int)r);
    if (r && !refused.empty()) {
        toast_.show(now, "import failed", "backup unreadable");
        return;
    }
    for (Preset& q : presets)
        if (q.path.empty() && !q.skip) {
            moved[q.rel] = q.path = eqs_.adopt(q.graphic, q.name, q.profile, q.gains, "off", now);
            stayed = stayed || q.path.empty();
        }
    text = render(false);
    if (!text.empty())
        merge_prefs(text, kImportKeys, kept, refused, now, true, true, false, LogBy::Unit, &left);
    for (const std::string& k : refused)
        stay(k);
    auto say = [](const char* what, const std::vector<std::string>& keys) {
        std::string all;
        for (const std::string& k : keys)
            all += " " + k;
        if (!all.empty())
            log_event("funeos: settings import %s:%s\n", what, all.c_str());
    };
    say("refused", stays);
    say("not on this player", left);
    if (role_to == "receiver" || role_to == "headphones") {
        BtCommand c;
        c.type = BtCommand::Role;
        c.role = role_to == "receiver" ? BtRole::Receiver : BtRole::Headphones;
        tap_.post(c);
    }
    if (rx_to == "on" || rx_to == "off")
        rx_switch(rx_to == "on", now);
    for (int o = 0; o < kEqOutputs; o++) {
        if (keep_eq[o])
            continue;
        EqSnap es = snaps[o];
        es.key = prefs().eq[o];
        es.graphic = prefs().eq_graphic[o];
        es.preset = prefs().eq_preset[o];
        eqs_.restore(o, es, now);
    }
    for (auto& [name, e] : ear_lines) {
        bool keep = name == heard_line[0] ? keep_eq[0] : name == heard_line[1] ? keep_eq[1] : ear_keep.count(name) > 0;
        if (keep)
            continue;
        e.key = remap(e.key, false, false);
        e.preset = remap(e.preset, true, false);
        eqs_.apply_ear(name, e, now);
    }
    eq_changed(now);
    for (BtRole role : {BtRole::Receiver, BtRole::Headphones}) {
        BtCodec Prefs::*codec = role == BtRole::Receiver ? &Prefs::bt_codec : &Prefs::bt_codec_headphones;
        if (prefs().*codec == cur.*codec || !bt_present_ || !bt_send_)
            continue;
        BtCommand c;
        c.type = BtCommand::Codec;
        c.role = role;
        c.codec = prefs().*codec;
        bt_send_->post(c);
    }
    if (stayed)
        toast_.show(now, "settings imported", "some settings stay as they are");
    else
        toast_.show(now, "settings imported", b.name);
}

}
