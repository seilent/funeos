#include "flow.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <system_error>

#include "../../player/lib/instwords.h"
#include "../../player/lib/md5.h"
#include "../../player/sig/sig.h"
#include "../../player/sys/cardlayout.h"
#include "../../player/sys/ext4.h"
#include "adb.h"
#include "evidence.h"
#include "fastboot.h"
#include "lock.h"
#include "ops.h"
#include "os.h"
#include "record.h"
#include "report.h"

namespace fd::inst {

namespace {

constexpr uint64_t kAllowMs = 1000, kBatteryMs = 30000, kSlowMs = 2000, kConnectMs = 5000;
constexpr uint64_t kHbStillMs = 10000, kHbGapMs = 3000, kProgressMs = 2000, kRestoreWaitMs = 30000;
constexpr uint64_t kStartMs = 40000, kHealthyMs = 900000, kOffBusMs = 60000, kGlUpMs = 3000;
constexpr uint64_t kMb = 1000000;
constexpr size_t kPushChunk = 4 * kSyncDataMax;
constexpr int kTriesMin = 3;
constexpr size_t kListShown = 20;
constexpr int64_t kUnlockWaitS = (int64_t)(kFbUnlockMs / 1000) + 300;
constexpr uint64_t kToFastbootMs = 60000, kGoneMs = 15000, kGoneStepMs = 500, kFaultGoneMs = 10000, kFbGoneMs = 2000;
constexpr uint64_t kSetupMs = 30000;
constexpr int kUnreadMax = 3, kLostMax = 10, kBootsMax = 4;
constexpr const char* kHardware = "icx1293";
constexpr const char* kNoChoice =
    "No backup choice is saved on this computer, so the Small partition backup is used.";
constexpr const char* kReadingInternal = "Reading the player's internal storage.";
constexpr const char* kRestoringAndroid =
    "The player may be restoring Android. Keep the cable in. Once it shows Android or funeOS, ";
constexpr const char* kRestoringLocked = "The player may be restoring Android. Once it shows funeOS, ";
constexpr const char* kBatterySupply = "/sys/class/power_supply/max1704x_battery";
constexpr uint64_t kBootWaitMs = 600000, kFsckWaitMs = 120000, kWdtResetMs = 60000;
constexpr uint64_t kModeWaitMs = kFsckWaitMs + kWdtResetMs;
constexpr const char *kFuneosRuns = "funeos_runs", *kRepick = "repick";
constexpr const char* kSonyLogo = "boot_logo";
constexpr const char* kSonyLogoFile = "boot_orange.bmp.gz";
constexpr uint64_t kSonyPartBytes = 8388608, kSonyLogoMax = 36864;
constexpr unsigned char kSonyLogoEnd[8] = {0x72, 0x96, 0x2e, 0xb8, 0x36, 0x30, 0x2a, 0x00};
constexpr const char* kA105Kinds[] = {"install", "reinstall", "update", "r1", "r2", "r3", "ra"};

std::string lowered(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return s;
}

std::string a345_series(UnitKind k)
{
    if (k == UnitKind::A30Download || unit_board(k) != Board::A30)
        return "";
    std::string n = unit_kind_name(k);
    return n.substr(0, n.find('-'));
}

UnitPick a345_pick(const std::vector<UsbDevice>& bus, const UnitPick& two, const std::string& series,
                   const std::string& data, const std::string& bound, bool loader)
{
    std::vector<UsbDevice> load, own;
    int a345 = 0;
    for (const UsbDevice& d : bus) {
        UnitKind k = unit_kind(d);
        if (unit_board(k) != Board::A30)
            continue;
        a345++;
        if (k == UnitKind::A30Download)
            load.push_back(d);
        else if (a345_series(k) == series)
            own.push_back(d);
    }
    if (series.empty() || load.size() + own.size() != 1)
        return two;
    UnitPick p = unit_pick(load.empty() ? own : load, data, bound, loader, Board::A30, true);
    if (p.state == "two-units")
        return two;
    p.others = two.others + a345 - 1;
    return p;
}

std::string first_line(const std::string& s) { return trimmed(s.substr(0, s.find('\n'))); }

std::string tool_line(const std::string& out)
{
    for (const std::string& l : lines_of(out)) {
        std::string t = trimmed(l);
        if (t.rfind(instwords::kRefill, 0) == 0)
            return t;
    }
    return "";
}

bool record_rewritten(const std::string& line)
{
    return line == instwords::ab_error(instwords::kBadMagic) || line == instwords::ab_error(instwords::kBadCrc);
}

std::string rewritten_pattern()
{
    return "'^" + instwords::ab_error("(") + instwords::kBadMagic + "|" + instwords::kBadCrc + ")$'";
}

std::string busy_pattern()
{
    return std::string("'^") + instwords::kRecordV1 + "([a-z]+ " + instwords::kWriting + "|" + instwords::kUpdate +
           "|" + instwords::kReflash + ") '";
}

std::string show_reason(const std::string& out)
{
    std::string t = tool_line(out);
    if (t.empty())
        t = first_line(out);
    return t.empty() ? std::string("funeos-abrefill show printed nothing") : t;
}

bool choices_parse(const std::string& v, bool& internal, PartSet& set)
{
    size_t sp = v.find(' ');
    if (sp == std::string::npos)
        return false;
    std::string word = v.substr(0, sp), rest = v.substr(sp + 1);
    if ((word != "on" && word != "off") || (rest != "nostock" && !part_set_parse(rest, set)))
        return false;
    if (rest == "nostock")
        set = PartSet::Small;
    internal = word == "on";
    return true;
}

std::string names_list(const std::vector<std::string>& names)
{
    std::string list;
    for (const std::string& n : names)
        list += (list.empty() ? "" : ", ") + n;
    return list;
}

std::string no_stock_parts(const std::vector<std::string>& names)
{
    return "The player's partition table has no " + names_list(names) + ". Only Sony's original "
           "layout is supported.";
}

std::string choices_damaged(const std::string& v, const Journal& j)
{
    std::string copy = j.folder().empty() ? std::string("the backup folder's ") + kJournalFile
                                          : path_join(j.folder(), kJournalFile);
    return "The saved backup choice is damaged ('" + journal_shown(v) + "'). Move " + j.path() + " and " + copy +
           " away to choose again.";
}

std::string gb(uint64_t n)
{
    char b[32];
    snprintf(b, sizeof b, "%.1f", (double)n / (1ull << 30));
    return b;
}

std::string screen_off_line(const std::string& line)
{
    if (line.empty())
        return kScreenOff;
    return line.find(kDarkScreen) == std::string::npos ? line + " " + kScreenOff : line;
}

bool entry_bytes(const A105Release& r, const UptEntry& e, std::string& out)
{
    out.clear();
    FILE* f = open_file(r.upt, "rb");
    if (!f)
        return false;
    out.resize(e.size);
    bool ok = seek_file(f, e.off) && fread(&out[0], 1, e.size, f) == e.size;
    fclose(f);
    uint8_t sha[32];
    sig::sha256(out.data(), out.size(), sha);
    return ok && std::equal(sha, sha + 32, e.sha);
}

bool put_backup(Adb& a, const std::vector<std::string>& lines)
{
    std::string b = run_file("funeos.backup");
    std::string cmd = std::string("grep -q '^") + instwords::kHold + "' " + run_file(instwords::kInstallFile);
    cmd += " && printf '%s\\n'";
    for (const std::string& l : lines)
        cmd += " " + quoted(l);
    return sh_ok(a, cmd + " > " + b + ".tmp && mv " + b + ".tmp " + b);
}

std::string md5_of(const std::string& data)
{
    Md5 m;
    m.update(data.data(), data.size());
    return m.hex();
}

std::string write_part(const Journal& j)
{
    std::string v = j.get("fb_write");
    return head_word(v.substr(std::min(v.size(), head_word(v).size() + 1)));
}

bool out_of_step(const FbReply& r)
{
    return r.status == FbStatus::Bad || r.status == FbStatus::Data ||
           (r.status == FbStatus::Fail && (r.text == "unknown command" || r.text == "buffer overflow"));
}

const char* const kGptNames[] = {"gpt-primary-34.img", "gpt-backup-33.img", "record.img"};
const char* const kNoCmdline = "funeOS on the player did not report its boot settings";
const char* const kNoCmdlineSerial = "funeOS answers, but reports no serial number.";

std::string usb_text(const UsbDevice& d, const std::string& what)
{
    char id[16];
    snprintf(id, sizeof id, "%04x:%04x", d.vid, d.pid);
    return std::string("The player's USB device ") + id + " " + what;
}

std::string no_serial_text(const UsbDevice& d)
{
    std::string why = d.serial_error.empty() ? "" : " (" + d.serial_error + ")";
    return usb_text(d, "reports no serial number" + why + ".");
}

std::string last_close(const Journal& j)
{
    std::string kind, last;
    for (const auto& l : j.lines()) {
        if (l.first == "flow")
            kind = head_word(l.second);
        std::string word = l.first == "stop" ? head_word(l.second) : l.first;
        if (journal_closes(l.first) && word != kFuneosRuns && (kind != "update" || word == "went_back"))
            last = word;
    }
    return last;
}

std::string copy_refused(const std::string& sc)
{
    for (const std::string& l : lines_of(sc)) {
        std::string t = trimmed(l);
        if (t.rfind(instwords::kStockCopy, 0) != 0)
            continue;
        std::string rest = t.substr(strlen(instwords::kStockCopy)), what = head_word(rest);
        std::string how = trimmed(rest.substr(what.size()));
        if (how != instwords::kCopyOk && how != instwords::kCopied && how != instwords::kCopyMounted)
            return what + " " + how;
    }
    return "";
}

bool refused_form(const std::string& refused)
{
    return trimmed(refused.substr(head_word(refused).size())).rfind(instwords::kCopyRefused, 0) == 0;
}

bool gpt_original(const std::string& primary)
{
    GptTable t;
    return gpt_parse(primary, t).empty() && t.find("userdata") && !t.find("funeos");
}

bool linked(const std::string& path) { return is_link(dir_of(path)) || is_link(path); }

Board kind_board(const std::string& kind)
{
    if (kind.rfind(kA30Prefix, 0) == 0)
        return Board::A30;
    if (kind.rfind(kDX160Prefix, 0) == 0)
        return Board::DX160;
    if (kind.rfind(kM500Prefix, 0) == 0)
        return Board::M500;
    for (const char* k : kA105Kinds)
        if (kind == k)
            return Board::A105;
    return Board::Any;
}

Sink into(std::string& to, size_t cap)
{
    return [&to, cap](const uint8_t* p, size_t n) {
        if (n > cap - to.size())
            return false;
        to.append((const char*)p, n);
        return true;
    };
}

struct CardReader : fd::FatReader {
    CardReader(Adb& a, const std::string& dev, const Stop& stop) : a(a), dev(dev), stop(stop) {}
    int read(uint64_t off, void* buf, size_t n) override
    {
        uint64_t count = (n + kSector - 1) / kSector;
        if (!n || off % kSector)
            return EINVAL;
        std::string out;
        if (!a.exec("dd if=" + dev + " bs=" + std::to_string(kSector) + " skip=" + std::to_string(off / kSector) +
                        " count=" + std::to_string(count) + " 2> /dev/null",
                    into(out, count * kSector), kAdbMsgMs, "", adb_rate_ms(kAdbMsgMs, count * kSector), stop) ||
            out.size() < n)
            return EIO;
        memcpy(buf, out.data(), n);
        return 0;
    }
    Adb& a;
    std::string dev;
    Stop stop;
};

}

const char* part_set_name(PartSet p)
{
    switch (p) {
    case PartSet::All:
        return "all";
    case PartSet::Small:
        return "small";
    case PartSet::None:
        break;
    }
    return "none";
}

bool part_set_parse(const std::string& s, PartSet& p)
{
    for (PartSet x : {PartSet::All, PartSet::Small, PartSet::None})
        if (s == part_set_name(x)) {
            p = x;
            return true;
        }
    return false;
}

const char* outcome_name(Outcome o)
{
    switch (o) {
    case Outcome::Done:
        return "done";
    case Outcome::Stopped:
        return "stopped";
    case Outcome::Cancelled:
        return "cancelled";
    case Outcome::Failed:
        break;
    }
    return "failed";
}

FlowResult Flow::install()
{
    want_ = "install";
    rel_ = io_.a105 && io_.a105->has_latest ? &io_.a105->latest : nullptr;
    return run();
}

FlowResult Flow::restore(const std::string& how)
{
    want_ = how == "android"    ? "r1"
            : how == "auto"     ? "ra"
            : how == "fastboot" ? "r2"
            : how == "locked"   ? "r3"
            : how == "sony"     ? "a30-restore"
            : how == "ibasso"   ? "dx160-restore"
            : how == "hiby"     ? "m500-restore"
                                : "";
    if (want_.empty() || !board_ships(kind_board(want_)))
        return {Outcome::Failed, "usage",
                kM500Ships    ? (kDX160Ships ? "restore android, fastboot, locked, sony, ibasso or hiby"
                                             : "restore android, fastboot, locked, sony or hiby")
                : kDX160Ships ? "restore android, fastboot, locked, sony or ibasso"
                              : "restore android, fastboot, locked or sony",
                ""};
    return run();
}

FlowResult Flow::backup()
{
    want_ = "a30-backup";
    return run();
}

FlowResult Flow::logs()
{
    pick_ = io_.pick;
    if (player_board(pick_) == Board::A30)
        return a30_check("export");
    want_ = "logs";
    return told(Outcome::Stopped, "logs_board", kLogsBoard, state_name()).res;
}

FlowResult Flow::run()
{
    run_id_ = random_hex(8);
    io_.log.add_folder(io_.folder);
    Journal fj;
    std::string fbad, fpath = path_join(io_.folder, kJournalFile);
    if (!io_.folder.empty() && file_exists(fpath) && fj.open(fpath, fbad, false))
        for (const auto& l : fj.lines())
            io_.log.add_record(l.first, l.second);
    if (want_ == "install") {
        std::vector<std::string> on = offered();
        pick_ = io_.pick;
        if (std::find(on.begin(), on.end(), pick_) == on.end()) {
            const UptBoard* b = sony_board(pick_);
            const char* file = b                 ? b->file
                               : pick_ == "dx160" ? kDX160Board.file
                               : pick_ == "m500"  ? kM500Board.file
                                                  : kA105Board.file;
            std::string why = fill(kA30NoRelease, {file, io_.ui.release_folder()});
            return told(Outcome::Failed, "release", why, state_name()).res;
        }
    }
    if (kind_board(want_) == Board::A30 ||
        (want_ == "install" && run_board() == Board::A30 && (io_.sony_release() || io_.sony_fetch_set())))
        a30_scan();
    for (;;) {
        lost_at_ = usb_.lost;
        if (io_.ui.cancelled()) {
            end_cleanup();
            return a30_end(cancelled().res);
        }
        Seen s = look();
        if (s.kind == UnitKind::None)
            wait_done("leave");
        Step st = ow_.rel ? own_turn(s) : s.kind == UnitKind::None ? wait_state(s) : dispatch(s);
        if (bound_ && j_.broken())
            return a30_end(journal_failed().res);
        if (st.kind == 2)
            return a30_end(st.res);
        if (st.kind == 0)
            nap(st.ms);
    }
}

void Flow::nap(uint64_t ms)
{
    io_.ui.tick();
    io_.clock.sleep_ms(ms);
}

Flow::Step Flow::again(uint64_t ms)
{
    Step s;
    s.ms = ms;
    return s;
}

void Flow::wait_done(const std::string& name)
{
    if (wait_name_ == name)
        wait_name_.clear();
}

void Flow::mode_seen(const std::string& mode)
{
    if (!mode.empty())
        wait_done("mode");
    if (mode != "format")
        wait_done("format");
}

Flow::Step Flow::flow_fail(const std::string& text)
{
    return bound_ && j_.flow_open() ? fail(text) : told(Outcome::Failed, "error", text, state_name());
}

Flow::Step Flow::mode_unread(Adb& a, const std::string& mode)
{
    if (!mode.empty())
        return flow_fail("funeOS on the player is in an unknown state ('" + mode + "').");
    std::string out, file = run_file("funeos.mode");
    int rc = -1;
    if (!sh(a, "test -e " + file + " && echo there && cat " + file + " && echo read; true", out, rc))
        return flow_fail("funeOS on the player did not report its state (" + a.error() + ").");
    std::vector<std::string> l = lines_of(out);
    bool there = !l.empty() && trimmed(l.front()) == "there", read = there && trimmed(l.back()) == "read";
    if (there && !read)
        return flow_fail("funeOS on the player could not read its state file " + file + ".");
    if (read && l.size() > 2 && !trimmed(l[1]).empty()) {
        mode_seen(trimmed(l[1]));
        return again(kSlowMs);
    }
    return bounded_wait("mode", kModeWaitMs, "funeOS is starting.",
                        "funeOS on the player did not finish starting in 3 minutes.");
}

Flow::Step Flow::mode_hold(Adb& a, const std::string& mode)
{
    mode_seen(mode);
    if (mode == "setup") {
        wait_line(kSetupRestarts);
        return again(kSlowMs);
    }
    if (mode == "format")
        return bounded_wait("format", kBootWaitMs, "funeOS is formatting its storage.",
                            "The player is still formatting its storage after 10 minutes.");
    if (mode == "choice")
        return stop("setup_choice", "funeOS on the player could not open its storage and asks what to do. ERASE AND "
                                    "FORMAT erases music and settings. Choose on the player, then " + rerun_word() +
                                    ".");
    if (mode == "error")
        return stop("setup_error", "funeOS on the player found more than one funeOS data partition and cannot set up "
                                   "its storage.");
    return mode_unread(a, mode);
}

Flow::Step Flow::bounded_wait(const std::string& name, uint64_t ms, const std::string& words, const std::string& text)
{
    uint64_t t = io_.clock.now_ms();
    if (name != wait_name_) {
        wait_name_ = name;
        wait_at_ = t;
    }
    if (t - wait_at_ < ms) {
        wait_line(words);
        return again(kSlowMs);
    }
    wait_name_.clear();
    if (want_ == "ra" && kind_ == "r1" && !j_.has("restore_asked"))
        return stop("not_started", text + " Start it into its recovery menu, then " + rerun_word() + ".");
    return flow_fail(text);
}

Flow::Step Flow::loader_wait(const std::string& text)
{
    if (io_.clock.now_ms() + 1 - loader_at_ < kToFastbootMs) {
        wait_line(kToLoader);
        return again(kSlowMs);
    }
    loader_at_ = 0;
    std::string why = text.empty() || text.back() != '.' ? text : text.substr(0, text.size() - 1);
    return flow_fail("The player did not restart into its bootloader in 1 minute" +
                     (why.empty() ? "" : " (" + why + ")") + ".");
}

Flow::Step Flow::now()
{
    Step s;
    s.kind = 1;
    return s;
}

Flow::Step Flow::reconnect()
{
    if (ow_.rel) {
        present(Gate::Wait, own_words());
        return again(kSlowMs);
    }
    Board b = flow_board();
    if (b == Board::DX160 && dx_.left_at && io_.clock.now_ms() + 1 - dx_.left_at < kDX160WindowMs)
        return again(kSlowMs);
    if (b == Board::M500 && (m5_.left_at || m5_.boot_at))
        return again(kSlowMs);
    bool init = !m5_.init.empty() && (m5_.fune || !flow_wrote());
    if (b == Board::M500 && (m5_.loader || init) && gate_ != Gate::Reconnect && m5_.cuts < kM500CutsMax) {
        io_.log.line("the connection to the player was lost, read again once it is back");
        m5_.cuts++;
        m5_.cut_at = m5_.cut_from = io_.clock.now_ms() + 1;
        m5_.wiped = false;
        usb_.close();
        present(Gate::Wait, m5_.loader ? kM500LoaderBack : kM500UsbBack);
        return again(kSlowMs);
    }
    if (b == Board::A30 || b == Board::DX160 || b == Board::M500) {
        if (gate_ == Gate::Reconnect)
            return again(kSlowMs);
        io_.log.line("the connection to the player was lost in this step");
        Step s;
        s.kind = 2;
        bool a30 = b == Board::A30;
        bool none = a30 && kind_ != "a30-restore" && a30_no_band_journal();
        const char* written = a30                ? (none ? kA30LostWritingNoBand : kA30LostWriting)
                              : b == Board::M500 ? kM500LostWriting
                                                 : kDX160LostWriting;
        const char* cut = a30_tie_.no_band || (a30_start_ && none) ? kA30LostCutNoBand : kA30LostCut;
        bool writing = flow_wrote() && !(b == Board::M500 && m5_.fune && !m5_.init.empty());
        const char* text = writing ? written
                           : a30        ? (a30_tie_.cut || a30_start_ ? cut : kA30Lost)
                                        : kDX160Lost;
        s.res = {Outcome::Failed, "lost", text, state_name()};
        return s;
    }
    if (io_.ui.cancelled())
        return again();
    if (kind_ == "r1" && j_.has("restore_asked")) {
        none_line(std::string(kWipePrompt) + " " + kDarkScreen);
        present(Gate::Wait, screen_off_line(none_));
        return again(kSlowMs);
    }
    if (flash_done() && none_ != kUnplugged) {
        io_.log.line("the player left the bus after the F writes: a restart");
        if (none_.empty())
            none_line(kAfterWrites);
        return again(kSlowMs);
    }
    io_.log.line("the connection to the player was lost in this step");
    std::string line = std::string(kUnplugged) + " " + kScreenOff;
    if (own_restart() && none_ != kUnplugged)
        line = screen_off_line(none_);
    present(Gate::Wait, line);
    return again(kSlowMs);
}

Flow::Step Flow::stop(const std::string& code, const std::string& text)
{
    if (lost())
        return reconnect();
    if (bound_)
        j_.add("stop", code + " " + text);
    io_.log.line("stop " + code + ": " + text);
    Step s;
    s.kind = 2;
    s.res = {Outcome::Stopped, code, text, state_name()};
    if (bound_)
        j_.copy();
    return s;
}

Flow::Step Flow::begin_again(const std::string& code, const std::string& text)
{
    if (lost())
        return reconnect();
    if (std::find(begun_again_.begin(), begun_again_.end(), code) != begun_again_.end())
        return stop(code, text + ". " + upper_first(rerun_word()) + ".");
    begun_again_.push_back(code);
    io_.log.line(code + ": " + text);
    if (!j_.add("stop", code + " " + text))
        return journal_failed();
    if (bound_)
        j_.copy();
    Board b = flow_board();
    kind_.clear();
    walk_.clear();
    walked_ = false;
    wait_name_.clear();
    wait_at_ = 0;
    model_checked_ = false;
    if (want_ == "install") {
        rel_ = io_.a105 && io_.a105->has_latest ? &io_.a105->latest : nullptr;
        Step w;
        if (b != Board::A30 && b != Board::DX160 && b != Board::M500 && io_.a105 && !pin(w))
            return w;
    }
    note(fill(kStartsOver, {text}));
    return again();
}

Flow::Step Flow::fail(const std::string& text)
{
    if (lost() || m5_left(kFbGoneMs))
        return reconnect();
    if (bound_ && (kind_ != "update" || j_.get("error") != text))
        j_.add("error", text);
    io_.log.line("error: " + text);
    Step s;
    s.kind = 2;
    s.res = {Outcome::Failed, "error", text, state_name()};
    return s;
}

Flow::Step Flow::fail(const std::string& text, const char* code)
{
    Step s = fail(text);
    if (s.res.code == "error")
        s.res.code = code;
    return s;
}

Flow::Step Flow::fb_fault(Fastboot& fb, const std::string& part)
{
    if (lost() || fb.fault().status == FbStatus::Okay)
        return reconnect();
    FbFault f = fb.fault();
    std::string at = part.empty() ? write_part(j_) : part, what = fb_what(f.cmd, at);
    fb.close();
    if (f.status == FbStatus::Timeout) {
        std::string secs = std::to_string((f.wait_ms + 999) / 1000);
        j_.add("fb_silent", secs + " " + f.cmd);
        io_.log.line("fastboot: no answer to " + f.cmd + " in " + secs + " s");
        return again();
    }
    if (gone(fb.id(), kFbGoneMs))
        return reconnect();
    if (f.status == FbStatus::OutTimeout) {
        j_.add("fb_wedged", f.cmd);
        note("The player's bootloader stopped reading from the computer at " + what + ".");
        return power_off();
    }
    std::string usb = std::string("USB error ") + usb_error_name(f.usb);
    if (f.size)
        return fail("The USB transfer to the player failed while writing " + at + " (" + usb + " after " +
                    std::to_string(f.sent) + " of " + std::to_string(f.size) + " bytes). Check the cable, then " +
                    rerun_word() + ".");
    std::string still = f.cmd.rfind("flash:", 0) == 0 ? "writing"
                        : f.cmd == "oem unlock"       ? "unlocking"
                        : f.cmd == "flashing lock"    ? "locking"
                                                      : "";
    std::string then = still.empty() ? std::string("Check the cable, then ")
                                     : "The player may still be " + still + ". Leave it on and connected, then ";
    return fail("The USB transfer to the player failed at " + what + " (" + usb + "). " + then + rerun_word() + ".");
}

Flow::Step Flow::done(const std::string& key, const std::string& text)
{
    Step s;
    s.kind = 2;
    s.res = {Outcome::Done, key, text, state_name()};
    if (bound_)
        j_.copy();
    return s;
}

Flow::Step Flow::told(Outcome o, const std::string& code, const std::string& text, const std::string& state)
{
    if (lost())
        return reconnect();
    io_.log.line(std::string(outcome_name(o)) + " " + code + ": " + text);
    Step s;
    s.kind = 2;
    s.res = {o, code, text, state};
    return s;
}

Flow::Step Flow::journal_failed()
{
    std::string text = "Your progress could not be saved (" + j_.last_error() +
                       "). Free space on that drive, then " + rerun_word() + ".";
    io_.log.line("error: " + text);
    Step s;
    s.kind = 2;
    s.res = {Outcome::Failed, "journal", text, state_name()};
    return s;
}

Flow::Step Flow::cancelled()
{
    Step s;
    s.kind = 2;
    s.res = {Outcome::Cancelled, "cancel", "Stopped after the last step.", state_name()};
    io_.log.line("cancelled");
    return s;
}

std::string Flow::state_name() const
{
    if (ow_.sent)
        return kOwnStateArmed;
    if (!bound_)
        return "Nothing on the player was changed.";
    if (flow_board() == Board::A30)
        return a30_state();
    if (flow_board() == Board::DX160)
        return dx_state();
    if (flow_board() == Board::M500)
        return m5_state();
    bool back = j_.has("gpt_written") || (kind_ == "r3" && (r3_back_ || j_.has("vbmeta_zero")));
    if (kind_ == "r1" || kind_ == "r2" || kind_ == "r3")
        return j_.has("done") || j_.has("full_stock_restored") ? "Android runs on the player."
               : j_.has("locked")                             ? "The bootloader is locked again. Android is starting."
               : back
                   ? "The original partition table is back. Android is starting."
               : kind_ == "r1" && j_.has("restore_asked")     ? kRestoringAndroid + rerun_word() + "."
               : kind_ == "r3" && j_.has("end_written")
                   ? kRestoringLocked + rerun_word() + ". If it shows its bootloader or Android, " +
                         io_.ui.install_funeos() + " again, then " + io_.ui.restore_locked() + "."
               : kind_ == "r1" && j_.has("from_install") ? "The install did not finish."
                                                         : "funeOS is on the player as before.";
    if (kind_ == "update")
        return j_.has("done")                  ? kA30StateFuneos
               : up_tried() && !j_.has("stop") ? kM500StateCopied
                                               : "funeOS is on the player as before.";
    if (j_.has("handed"))
        return kStateHanded;
    if (flash_done())
        return "funeOS is written to the player. Android stays on the player.";
    if (j_.has("flash_F"))
        return "The bootloader is unlocked. Android still starts.";
    std::string done = head_word(j_.get("unlock_done"));
    bool left = j_.later("loader_left", "run"), refused = done == "refused";
    bool unlocked = j_.has("unlock_done") && !refused && done != "no" && done != "lost";
    if (j_.has("unlock_start") && !refused)
        return left && unlocked ? "The bootloader is unlocked, and Android was reset."
                                : "The bootloader is unlocked or still unlocking. Unlocking resets Android.";
    if (refused)
        return "The bootloader is still locked. Android may have been reset.";
    if (j_.has("to_fastboot"))
        return left ? "Nothing on the player was changed. Android is starting."
                    : "The player is in its bootloader. Android is unchanged.";
    return "Nothing on the player was changed.";
}

std::string Flow::rerun_word(bool hand) const
{
    return hand ? std::string("run the installer again") : io_.ui.rerun(want_ == "install");
}

std::string Flow::silent_what() const
{
    std::string v = j_.get("fb_silent"), secs = head_word(v);
    return fb_what(v.substr(std::min(v.size(), secs.size() + 1)), write_part(j_)) + " in its time limit (" + secs +
           " s)";
}

void Flow::show(Gate g, const std::vector<std::string>& args)
{
    if (!lost())
        present(g, gate_text(g, args));
}

void Flow::present(Gate g, const std::string& text)
{
    if (g == gate_ && text == gate_text_)
        return;
    gate_ = g;
    gate_text_ = text;
    io_.log.line(std::string("gate ") + (g == Gate::Wait ? "wait" : gate_name(g)) + ": " + text);
    io_.ui.gate(g, text);
}

void Flow::drop(Gate g)
{
    if (gate_ != g)
        return;
    gate_ = Gate::None;
    io_.ui.gate_off();
}

void Flow::opened()
{
    drop(Gate::Busy);
    drop(Gate::Udev);
    if ((!dx_.staged || !dx_.inf.empty()) && (!m5_.staged || !m5_.inf.empty()))
        drop(Gate::Driver);
}

void Flow::wait_line(const std::string& text) { show(Gate::Wait, {text}); }

void Flow::note(const std::string& text)
{
    io_.log.line("note: " + text);
    io_.ui.say(text);
}

void Flow::version_line(const std::string& version)
{
    std::string line = fill(kPutsVersion, {version});
    io_.log.line(line);
    if (io_.release_say)
        io_.release_say(line);
    else
        io_.ui.say(line);
}

void Flow::none_line(const std::string& text)
{
    none_ = text;
    restart_at_ = io_.clock.now_ms() + 1;
}

bool Flow::own_restart() const
{
    return restore_at_ || loader_at_ || (restart_at_ && io_.clock.now_ms() + 1 - restart_at_ < kToFastbootMs);
}

Board Flow::flow_board() const
{
    Board b = kind_board(kind_);
    if (b == Board::Any && dx_.on)
        return Board::DX160;
    if (b == Board::Any && m5_.on)
        return Board::M500;
    return b == Board::Any && want_ != "install" ? kind_board(want_) : b;
}

std::vector<std::string> Flow::offered() const
{
    std::vector<std::string> on;
    if ((io_.a105 && io_.a105->any()) || io_.a105_bad)
        on.push_back("a105");
    for (size_t i = 0; i < kSonyCount; i++)
        if (sony_ships(*kSonyBoards[i]) && (io_.release_sony[i] || !io_.sony_why[i].empty() || io_.fetch_sony[i]))
            on.push_back(kSonyBoards[i]->board);
    if (io_.release_dx160 || io_.fetch_dx160)
        on.push_back("dx160");
    if (io_.release_m500 || io_.fetch_m500)
        on.push_back("m500");
    return on;
}

Board Flow::run_board() const
{
    Board b = flow_board();
    if (b == Board::A30 || b == Board::DX160 || b == Board::M500)
        return b;
    if (want_ != "install" || (bound_ && serial_form(key_)))
        return Board::A105;
    std::vector<std::string> on = offered();
    if (!pick_.empty())
        return player_board(pick_);
    return on.size() > 1 ? Board::Any : on.empty() ? Board::A105 : player_board(on[0]);
}

std::vector<UsbDevice> Flow::bus_list()
{
    std::vector<UsbDevice> bus = io_.usb.list();
    std::vector<std::string> now;
    bus_download_ = false;
    for (const UsbDevice& d : bus) {
        char id[16];
        snprintf(id, sizeof id, "%04x:%04x", d.vid, d.pid);
        now.push_back(std::string(id) + " at " + d.id);
        bus_download_ = bus_download_ || unit_kind(d) == UnitKind::A30Download;
    }
    for (size_t i = 0; i < now.size(); i++)
        if (std::find(bus_.begin(), bus_.end(), now[i]) == bus_.end())
            io_.log.line("usb " + now[i] + " arrived, " + unit_kind_name(unit_kind(bus[i])) +
                         (bus[i].access == UsbError::Ok ? "" : std::string(", ") + usb_error_name(bus[i].access)));
    for (const std::string& b : bus_)
        if (std::find(now.begin(), now.end(), b) == now.end())
            io_.log.line("usb " + b + " left");
    bus_ = now;
    return bus;
}

Seen Flow::look()
{
    Seen s;
    bool loader = bound_ && (journal_unlock_running(j_) || journal_lock_running(j_));
    Board run = run_board();
    std::vector<UsbDevice> bus = bus_list();
    a30_modes_.clear();
    for (const UsbDevice& d : bus)
        a30_modes_.push_back(a345_mode(d));
    UnitPick p = unit_pick(bus, io_.data, serial_, loader, run, run == Board::A30);
    if (p.state == "two-units" && run == Board::A30)
        p = a345_pick(bus, p, want_ == "install" ? pick_ : "", io_.data, serial_, loader);
    if (!p.state.empty()) {
        s.state = p.state;
        s.why = p.why;
        s.others = p.others;
        return s;
    }
    const UsbDevice& d = p.dev;
    Board board = unit_board(p.kind);
    if (run == Board::Any && board == Board::DX160 && !io_.release_dx160 && !io_.fetch_dx160) {
        s.state = "none";
        s.others = p.others + 1;
        return s;
    }
    if (dx_.boot_at && board == Board::DX160) {
        s.dev = d;
        s.kind = p.kind;
        s.state = unit_kind_name(p.kind);
        return s;
    }
    if (run == Board::Any && board == Board::M500 && !io_.release_m500 && !io_.fetch_m500) {
        s.state = "none";
        s.others = p.others + 1;
        return s;
    }
    if (m5_.boot_at && board == Board::M500) {
        s.dev = d;
        s.kind = p.kind;
        s.state = unit_kind_name(p.kind);
        return s;
    }
    std::string mine = serial_.size() >= 4 ? serial_.substr(serial_.size() - 4) : "";
    for (char& c : mine)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    UnitKind k = p.kind;
    bool full = k != UnitKind::Funeos && k != UnitKind::FuneosNoAdb && k != UnitKind::A30Funeos &&
                k != UnitKind::A40Funeos && k != UnitKind::A50Funeos && k != UnitKind::DX160Funeos &&
                k != UnitKind::DX160Loader && k != UnitKind::M500Init && d.serial.size() > 4 && !serial_unread(d);
    bool other = full ? lowered(d.serial) != lowered(serial_) : !unit_tail(d).empty() && unit_tail(d) != mine;
    if (!mine.empty() && other) {
        s.state = "other-serial";
        s.dev = d;
        return s;
    }
    if (d.access == UsbError::Access && k != UnitKind::StockRecovery && board != Board::A30) {
#ifdef _WIN32
        s.state = "busy";
#else
        s.state = "noperm";
#endif
        return s;
    }
    if (driver_missing(d, k)) {
        s.state = "nodriver";
        s.dev = d;
        return s;
    }
    s.dev = d;
    s.kind = k;
    s.state = unit_kind_name(k);
    return s;
}

Flow::Step Flow::wait_state(const Seen& s)
{
    if (s.state == "units-unread")
        return fail(s.why);
    if (s.state == "none") {
        bool own = own_restart();
        restore_at_ = 0;
        if (!none_since_)
            none_since_ = io_.clock.now_ms() + 1;
        if (run_board() == Board::A30 && s.others && !others_said_) {
            others_said_ = true;
            io_.log.line("a30 other players on the bus (" + std::to_string(s.others) +
                         "): the download mode entry goes on");
        }
        if (run_board() == Board::A30) {
            return a30_step(s);
        } else if (run_board() == Board::DX160) {
            return dx_none(s);
        } else if (run_board() == Board::M500) {
            return m5_none(s);
        } else if (kind_ == "update" && (up_armed() || up_met_) && up_at_ &&
                   io_.clock.now_ms() + 1 - none_since_ >= kHealthyMs) {
            return up_unseen();
        } else if (s.others && !own) {
            show(Gate::OtherBoard);
        } else if ((want_ == "r2" || (want_ == "ra" && kind_ == "r2")) &&
                   io_.clock.now_ms() + 1 - none_since_ >= kToFastbootMs) {
            show(Gate::ToFastboot);
        } else if (rec_keys_) {
            show(Gate::ToRecovery);
        } else if (!seen_) {
            show(Gate::Plug);
        } else if (none_ == kUnplugged ||
                   (none_ == kAfterWrites && flash_done() && io_.clock.now_ms() + 1 - none_since_ >= kOffBusMs)) {
            wait_line(std::string(kUnplugged) + " " + kScreenOff);
        } else {
            wait_line(screen_off_line(none_));
        }
        return again();
    }
    none_since_ = 0;
    uint64_t now = io_.clock.now_ms() + 1;
    if (m5_.cut_at)
        m5_.cut_at = now;
    bool held = s.state == "noperm" || s.state == "busy" || s.state == "nodriver";
    bool back = held && ((m5_.cut_at && now - m5_.cut_from < kSetupMs) ||
                         (!m5_.init.empty() && !m5_.left_at && now - m5_.seen_at < kSetupMs));
    if (back)
        wait_line(m5_.loader ? kM500LoaderBack : kM500UsbBack);
    else if (s.state == "two-units")
        show(Gate::One);
    else if (s.state == "other-serial")
        show(Gate::Same, {journal_shown(s.dev.serial), io_.ui.start_over(want_ == "install")});
    else if (s.state == "noperm")
        show(Gate::Udev, {udev_command()});
    else if (s.state == "busy")
        show(Gate::Busy);
    else if (s.state == "nodriver")
        no_driver(s.dev);
    return again(held ? kSlowMs : 1000);
}

bool Flow::adb_up(const Seen& s, Adb& a, Step& w, bool auth)
{
    bool leaving = s.kind == UnitKind::Funeos && loader_at_;
    if (s.dev.serial.empty() && s.dev.serial_named && s.dev.access != UsbError::Ok) {
        w = open_failed(s.dev.access, s.dev);
        return false;
    }
    if (s.dev.serial.empty() && s.dev.serial_named) {
        std::string text = usb_text(s.dev, "has a serial number that did not read (" + s.dev.serial_error + ").");
        if (leaving) {
            w = loader_wait(text);
            return false;
        }
        io_.log.line("adb device " + s.dev.id + ": " + text);
        if (kind_ == "r1" && j_.has("restore_asked"))
            w = lost() ? reconnect() : restore_wait(s.dev);
        else
            w = gone(s.dev.id, unanswered_ ? 0 : kFaultGoneMs, s.kind) ? reconnect() : session_lost(s);
        return false;
    }
    UsbError e = a.open(s.dev);
    if (e != UsbError::Ok) {
        w = open_failed(e, s.dev, a.open_step());
        return false;
    }
    opened();
    AdbState st = a.connect(auth ? &io_.key : nullptr, kConnectMs);
    uint64_t asked = io_.clock.now_ms();
    while (st == AdbState::NeedAllow) {
        std::string fp = io_.key.fingerprint();
        std::string text = gate_text(Gate::Allow, {fp.substr(fp.size() > 8 ? fp.size() - 8 : 0)});
        if (unit_board(s.kind) == Board::DX160 && io_.clock.now_ms() - asked >= kDX160WindowMs)
            text += std::string(" ") + kDX160Recovery;
        if (!lost())
            present(Gate::Allow, text);
        if (io_.ui.cancelled()) {
            a.close();
            w = cancelled();
            return false;
        }
        io_.ui.tick();
        st = a.wait_allow(kAllowMs);
    }
    if (st != AdbState::Connected) {
        std::string text = "The USB debugging connection to the player did not open (" + a.error() + ").";
        a.close();
        if (leaving) {
            w = loader_wait(text);
        } else if (kind_ == "r1" && j_.has("restore_asked")) {
            io_.log.line("restore: " + text);
            w = lost() ? reconnect() : restore_wait(s.dev);
        } else {
            w = cut_off(s.dev, kFaultGoneMs) ? reconnect() : fail(text);
        }
        return false;
    }
    restore_at_ = 0;
    drop(Gate::Allow);
    if (leaving) {
        std::string boot = sh_text(a, "cat /proc/sys/kernel/random/boot_id");
        if (boot.empty() || loader_boot_.empty() || boot == loader_boot_) {
            a.close();
            w = loader_wait("");
            return false;
        }
        loader_at_ = 0;
    }
    if (s.dev.id != unread_id_) {
        unread_ = 0;
        unanswered_ = 0;
        unread_id_ = s.dev.id;
    }
    bool own = s.kind == UnitKind::Funeos || (bound_ && s.dev.serial.empty() && unit_board(s.kind) != Board::DX160 &&
                                              unit_board(s.kind) != Board::M500);
    if (own && !adb_ours(a, s, w)) {
        a.close();
        return false;
    }
    if (!seen_outside(w, s.kind == UnitKind::Funeos ? &a : nullptr)) {
        a.close();
        return false;
    }
    return true;
}

bool Flow::adb_ours(Adb& a, const Seen& s, Step& w, std::string* got)
{
    w = again();
    std::string serial, read;
    bool fune = s.kind == UnitKind::Funeos;
    int rc = -1;
    bool ran = sh(a, fune ? "cat /proc/cmdline" : "getprop ro.serialno", read, rc);
    if (ran && rc == 0 && fune) {
        serial = cmdline_value(read, "androidboot.serialno");
        std::string hw = cmdline_value(read, "androidboot.hardware");
        if (hw != kHardware) {
            io_.log.line("adb device " + s.dev.id + " is not an NW-A105 (cmdline hardware '" + hw + "')");
            show(Gate::NotA105);
            return false;
        }
    } else if (ran && rc == 0) {
        serial = trimmed(read);
    }
    if (serial.empty()) {
        bool failed = !ran || rc != 0;
        std::string unread = !ran ? a.error() : "exit " + std::to_string(rc);
        if (a.restarted() || sh_text(a, "echo ok") != "ok") {
            w = session_lost(s);
            return false;
        }
        std::string what = fune ? kNoCmdline : "Android on the player did not report its serial number";
        std::string none = fune ? kNoCmdlineSerial : "Android answers, but reports no serial number.";
        w = fail(failed ? what + " (" + unread + ")." : none);
        return false;
    }
    unread_ = 0;
    unanswered_ = 0;
    drop(Gate::Reconnect);
    if (got)
        *got = serial;
    if (!bound_ || lowered(serial) == lowered(serial_)) {
        drop(Gate::Same);
        return true;
    }
    io_.log.line("adb device " + s.dev.id + " reads serial " + serial + ", not this run's player");
    show(Gate::Same, {journal_shown(serial), io_.ui.start_over(want_ == "install")});
    return false;
}

Flow::Step Flow::session_lost(const Seen& s, bool restore)
{
    usb_.close();
    std::string tail = restore ? std::string(" ") + kDarkScreen : std::string();
    std::string what = restore ? ": adb did not connect, " : ": serial unread, ";
    if (++unanswered_ < kLostMax) {
        if (!restore)
            io_.log.line("adb device " + s.dev.id + ": the session was lost, read again");
        bool fune = s.kind == UnitKind::Funeos || s.kind == UnitKind::M500Init || s.kind == UnitKind::A30Funeos ||
                    s.kind == UnitKind::A40Funeos || s.kind == UnitKind::A50Funeos || s.kind == UnitKind::DX160Funeos;
        std::string who = fune                             ? "funeOS"
                          : s.kind == UnitKind::Fastboot   ? "The player's bootloader"
                                                           : "Android";
        wait_line(who + " is reconnecting its USB." + tail);
        return again();
    }
    if (unread_ + 1 < kUnreadMax) {
        unread_++;
        io_.log.line("adb device " + s.dev.id + what + "read again");
        return again();
    }
    if (unread_ + 1 == kUnreadMax) {
        unread_++;
        io_.log.line("adb device " + s.dev.id + what + "replug");
    }
    present(Gate::Reconnect, gate_text(Gate::Reconnect) + tail);
    return again();
}

Flow::Step Flow::restore_wait(const UsbDevice& d)
{
    uint64_t t = io_.clock.now_ms() + 1;
    UnitKind k = unit_kind(d);
    if (!restore_at_ || d.id != restore_id_ || k != restore_kind_) {
        restore_id_ = d.id;
        restore_kind_ = k;
        restore_at_ = t;
    }
    if (t - restore_at_ < kRestoreWaitMs)
        return reconnect();
    Seen s;
    s.dev = d;
    s.kind = k;
    return session_lost(s, true);
}

bool Flow::fb_ours(Fastboot& fb, const Seen& s, Step& w)
{
    if (fb.busy_unlock() && !s.dev.serial.empty())
        return true;
    FbProbe p = fb.busy_unlock() ? fb.identify(serial_) : fb.probe();
    std::string listed = s.dev.serial.empty() ? fb.serial() : s.dev.serial;
    bool judge = !fb.busy_unlock() && !listed.empty() && lowered(listed) == lowered(serial_) &&
                 j_.later("fb_silent", "fb_verdict");
    if (p == FbProbe::Ours && judge && !fb.probe_clean()) {
        std::string v = j_.get("fb_silent"), secs = head_word(v), cmd = v.substr(std::min(v.size(), secs.size() + 1));
        j_.add("fb_verdict", "stale");
        w = desync(fb, cmd + ": no answer in " + secs + " s, then stale bytes", false);
        return false;
    }
    if (p == FbProbe::Ours && judge) {
        j_.add("fb_verdict", "lost");
        fb.close();
        w = fail("The player's bootloader did not answer " + silent_what() + ". " + upper_first(rerun_word()) + ".");
        return false;
    }
    std::string known = s.dev.id + " " + lowered(s.dev.serial);
    if (p == FbProbe::Ours && !fb.busy_unlock() && !s.dev.serial.empty() && known != fb_known_) {
        if (!fb.probe_clean())
            fb.drain();
        p = fb.identify(serial_);
        if (p == FbProbe::Ours)
            fb_known_ = known;
    }
    if (p == FbProbe::Ours) {
        drop(Gate::Same);
        return true;
    }
    if (p == FbProbe::Desync) {
        if (judge)
            j_.add("fb_verdict", "desync");
        w = desync(fb, fb.probe_text(), false);
        return false;
    }
    std::string other = fb.serial().empty() ? "unknown" : fb.serial();
    fb.close();
    if (p == FbProbe::Silent) {
        if (judge) {
            j_.add("fb_verdict", "silent");
            note("The player's bootloader did not answer " + silent_what() + " and does not answer now.");
        }
        w = power_off();
        return false;
    }
    show(Gate::Same, {journal_shown(other), io_.ui.start_over(want_ == "install")});
    w = again();
    return false;
}

Flow::Step Flow::power_off()
{
    if (lost())
        return reconnect();
    if (io_.clock.unix_s() < flash_until())
        return again(kSlowMs);
    show(Gate::PowerOff);
    return again();
}

Flow::Step Flow::desync(Fastboot& fb, const std::string& what, bool flush)
{
    std::string line = shown_text(what, false);
    bool twice = j_.later("desync", "run");
    io_.log.line("fastboot out of step: " + line);
    if (!j_.add("desync", line)) {
        fb.close();
        return journal_failed();
    }
    if (twice) {
        fb.close();
        return fail("The player's bootloader is out of step (" + line + ").");
    }
    if (flush)
        fb.flush();
    return leave_fastboot(fb);
}

Flow::Step Flow::leave_blocked(Fastboot& fb)
{
    if (left_blocked_++ == 0)
        return leave_fastboot(fb);
    fb.close();
    return power_off();
}

Flow::Step Flow::leave_fastboot(Fastboot& fb) { return leave_loader(fb) ? again() : power_off(); }

bool Flow::leave_loader(Fastboot& fb)
{
    none_line("");
    for (int i = 0; i < 2; i++) {
        bool sent = fb.reboot().ok();
        if (gone(fb.id(), kGoneMs) && (sent || gone(fb.id(), 0))) {
            fb.close();
            return true;
        }
    }
    fb.close();
    return false;
}

std::string Flow::loader_end(Fastboot& fb)
{
    if (kind_ != "install" || j_.has("flash_F"))
        return "";
    if (!leave_loader(fb) || !gone(fb.id(), 0))
        return std::string(" ") + kDarkScreen;
    lost_at_ = usb_.lost;
    j_.add("loader_left", unix_text());
    return "";
}

bool Flow::m5_left(uint64_t ms)
{
    if (m5_.init.empty())
        return false;
    auto there = [&] {
        for (const UsbDevice& d : usb_.list())
            if (d.id == m5_.init && d.addr == m5_.addr && unit_kind(d) == UnitKind::M500Init)
                return true;
        return false;
    };
    for (uint64_t t = 0; there(); t += kGoneStepMs) {
        if (io_.ui.cancelled())
            return false;
        if (t >= ms) {
#ifdef _WIN32
            usb_.close();
            return !there();
#else
            return false;
#endif
        }
        nap(kGoneStepMs);
    }
    return true;
}

bool Flow::cut_off(const UsbDevice& d, uint64_t ms)
{
    UnitKind kind = unit_kind(d);
    if (kind == UnitKind::M500Init && d.id == m5_.init)
        return lost() || m5_left(ms);
    return lost() || gone(d.id, ms, kind);
}

bool Flow::gone(const std::string& id, uint64_t ms, UnitKind kind)
{
    for (uint64_t t = 0;; t += kGoneStepMs) {
        bool there = false;
        for (const UsbDevice& d : usb_.list())
            there = there || (d.id == id && unit_kind(d) == kind);
        if (!there)
            return true;
        if (t >= ms)
            return false;
        if (io_.ui.cancelled())
            return true;
        nap(kGoneStepMs);
    }
}

bool Flow::fb_blocked() const { return j_.later("desync", "desync_clear"); }

int64_t Flow::flash_until() const
{
    std::string v = j_.get("fb_write");
    if (v.rfind("start ", 0) != 0)
        return 0;
    std::istringstream in(v.substr(6));
    std::string part;
    uint64_t size = 0;
    int64_t at = 0;
    if (!(in >> part >> size >> at))
        return 0;
    return at + (int64_t)((fb_flash_ms(size) + 999) / 1000);
}

bool Flow::seen_outside(Step& w, Adb* a)
{
    if (!bound_)
        return true;
    if (fb_blocked())
        j_.add("desync_clear", unix_text());
    if (!j_.later("fb_silent", "fb_verdict"))
        return true;
    j_.add("fb_verdict", "outside");
    std::string text = "The player restarted after its bootloader did not answer " + silent_what() + ".", cmdline;
    bool armed = a && rel_ && sh_cat(*a, "/proc/cmdline", cmdline) &&
                 !cmdline_has(cmdline, "skip_initramfs") &&
                 rec_mine(rec_view(*a), Orientation::funeos_on(cmdline_value(cmdline, "androidboot.slot_suffix")));
    w = fail(text + (armed ? " The player is waiting in its recovery menu; " + rerun_word() + "."
                           : " " + upper_first(rerun_word()) + "."));
    return false;
}

Flow::Step Flow::open_failed(UsbError e, const UsbDevice& d, const std::string& step)
{
    if (e != UsbError::Busy && e != UsbError::Access && e != UsbError::NoDriver && e != UsbError::NoDevice) {
        bool leaving = unit_kind(d) == UnitKind::Funeos && loader_at_;
        if (!leaving && kind_ == "r1" && j_.has("restore_asked"))
            return lost() ? reconnect() : restore_wait(d);
        uint64_t ms = unit_kind(d) == UnitKind::Fastboot ? kFbGoneMs : kFaultGoneMs;
        if (cut_off(d, ms)) {
            if (!leaving)
                return reconnect();
            wait_line(kToLoader);
            return again(kSlowMs);
        }
        std::string text = usb_text(d, "failed at " + step + " (" + usb_error_name(e) + ").");
        return leaving ? loader_wait(text) : flow_fail(text);
    }
    bool download = unit_kind(d) == UnitKind::A30Download;
#ifdef _WIN32
    bool busy = e == UsbError::Busy || e == UsbError::Access;
    if (e == UsbError::NoDriver)
        no_driver(d);
#else
    bool busy = e == UsbError::Busy;
    if (e == UsbError::Access && !lost())
        present(Gate::Udev, download ? fill(kA30Udev, {udev_command()}) : gate_text(Gate::Udev, {udev_command()}));
#endif
    if (busy && !lost())
        present(Gate::Busy, download ? kA30Busy : gate_text(Gate::Busy));
    return again(busy || e == UsbError::Access || e == UsbError::NoDriver ? kSlowMs : 1000);
}

void Flow::no_driver(const UsbDevice& d)
{
    io_.ui.driver(d);
    if (!lost())
        present(Gate::Driver, no_driver_text(d));
}

bool Flow::bind(const std::string& key, Step& w)
{
    std::string why;
    io_.log.add_key(key);
    io_.log.add_key(journal_shown(key));
    if (!unit_key_ok(key)) {
        w = fail("The player reports a serial number that cannot be used (" + journal_shown(key) + ").");
        return false;
    }
    key_ = key;
    if (flow_board() == Board::A30)
        pending_ = j_;
    bool made = path_missing(unit_dir(io_.data, key));
    if (!j_.open(path_join(unit_dir(io_.data, key), kJournalFile), why)) {
        w = fail(why);
        return false;
    }
    if (made)
        io_.log.retag(io_.data, key);
    if (j_.lines().empty()) {
        std::string from = !io_.folder.empty() && !other_set_ ? io_.folder : default_folder(key), lwhy;
        io_.log.add_folder(from);
        if (file_exists(path_join(from, kJournalFile))) {
            bool damaged = false;
            if (j_.load_copy(from, key, lwhy, &damaged)) {
                note("Loaded the saved progress from " + from + ".");
            } else if (damaged) {
                w = fail(lwhy, "journal");
                return false;
            } else {
                io_.log.line("journal copy not loaded: " + lwhy);
            }
        }
    }
    if (!j_.bind_unit(key, why)) {
        w = fail(why);
        return false;
    }
    io_.log.open(log_path(io_.data, io_.clock.unix_s(), key));
    bound_ = true;
    return want_ != "install" || flow_board() == Board::A30 || flow_board() == Board::DX160 ||
           flow_board() == Board::M500 || !io_.a105 || pin(w);
}

bool Flow::pin(Step& w)
{
    const A105Set& set = *io_.a105;
    std::istringstream line(j_.get("release"));
    std::string sha, version;
    line >> sha >> version;
    auto noted = [&](const std::vector<std::pair<std::string, std::string>>& in) -> const std::string* {
        for (const auto& p : in)
            if (p.first == sha)
                return &p.second;
        return nullptr;
    };
    bool keeps = journal_keeps_release(j_) && !sha.empty() && (!rel_ || sha != rel_->sha_hex);
    std::string f = j_.get("flash_F");
    bool half = journal_wrote_funeos(j_) && f.rfind("done ", 0) != 0;
    if (keeps && rel_ && !half && io_.version_pick == VersionPick::Older) {
        bool card = f.empty();
        note(fill(kPinDropped, {journal_shown(version), rel_->version}));
        io_.log.line("the kept release " + sha + " is dropped for " + rel_->version + ", flash_F " +
                     (f.empty() ? "none" : f));
        if (!j_.add(card ? "card_drop" : "stop", card ? sha : kRepick + (" " + sha))) {
            w = journal_failed();
            return false;
        }
        return true;
    }
    if (keeps) {
        if (const A105Release* k = set.find(sha)) {
            if (rel_)
                note(fill(kPinKept, {k->version}));
            rel_ = k;
            return true;
        }
        const std::string *refused = noted(set.refused), *failed = noted(set.failed);
        std::string v = journal_shown(version);
        if (refused && journal_wrote_funeos(j_)) {
            io_.log.line("the kept release " + sha + ": " + *refused);
            w = told(Outcome::Stopped, "pin_refused", fill(kPinRefused, {v, io_.ui.restore_android()}), state_name());
            return false;
        }
        if (refused) {
            io_.log.line("the kept release " + sha + ": " + *refused + "; the card is pushed again");
            if (!j_.add("card_drop", sha)) {
                w = journal_failed();
                return false;
            }
        } else if (failed || (!rel_ && set.folder.empty())) {
            w = told(Outcome::Failed, "release",
                     failed ? fill(kNotDownloaded, {*failed, io_.ui.retry(true)}) : set.none, state_name());
            return false;
        } else {
            w = told(Outcome::Stopped, "pin_missing",
                     set.folder.empty() ? fill(kPinMissing, {v, upper_first(rerun_word())})
                                        : fill(kPinNotInFolder, {v, set.folder, io_.ui.release_folder()}),
                     state_name());
            return false;
        }
    }
    if (!rel_)
        w = told(Outcome::Failed, "release", set.none, state_name());
    return rel_ != nullptr;
}

bool Flow::pending_start(std::string& why)
{
    std::string dir = unit_dir(io_.data, kA30Pending), path = path_join(dir, kJournalFile), mode, run, bad;
    if (linked(path)) {
        why = "The installer's progress file " + path + " is a link. Move it away, then run the installer again.";
        return false;
    }
    Journal old;
    bool read = file_exists(path) && old.open(path, bad);
    std::istringstream in(old.kept("flow"));
    in >> mode >> run;
    if (file_exists(path) && (!read || run != run_id_)) {
        if (read && old.flow_open())
            old.add("stop", "stale");
        std::string text;
        read_file(path, text, kRecordMax);
        std::vector<std::string> rows = lines_of(text);
        for (const std::string& l : rows) {
            size_t sp = l.find(' ');
            io_.log.add_record(l.substr(0, sp), sp == std::string::npos ? "" : l.substr(sp + 1));
        }
        for (const std::string& l : rows)
            io_.log.line("stale " + path + ": " + l);
        if (!bad.empty())
            io_.log.line("stale " + path + ": " + bad);
        if (!remove_file(path)) {
            why = path + " could not be removed.";
            return false;
        }
    }
    return j_.open(path, why);
}

bool Flow::begin(const Seen& s, const std::string& mode, Step& w)
{
    std::string open = j_.flow_open() ? j_.flow() : "";
    bool r2 = (s.kind == UnitKind::Fastboot && open != "install" && open != "reinstall") ||
              (s.kind == UnitKind::Funeos && (mode == "recovery" || mode == "choice" || mode == "error"));
    std::string want = want_ != "ra" ? want_ : open == "r1" || open == "r2" ? open : r2 ? "r2" : "r1";
    bool unlocking = s.kind == UnitKind::Fastboot && journal_unlock_running(j_) &&
                     io_.clock.unix_s() - journal_time(j_.get("unlock_start")) < kUnlockWaitS;
    if (flow_board() == Board::A30) {
        bool wrote = journal_broken(j_) || (!open.empty() && j_.has("write"));
        if (!a30_mode(wrote, w))
            return false;
        if (kind_ != "a30-resume") {
            bool hung = !open.empty() && !wrote && j_.get("misc") == "hung";
            if (!open.empty() && !wrote)
                j_.add("stop", "stale");
            j_.start(kind_, run_id_, io_.clock.unix_s());
            if (hung)
                j_.add("misc", "hung");
        }
        std::string pend = pending_.path();
        if (j_.merge(pending_) && (linked(pend) || !(remove_file(pend) && remove_dir(dir_of(pend)))))
            io_.log.line("the pending journal " + pend + " stays");
    } else if (flow_board() == Board::DX160) {
        if (!dx_mode(w))
            return false;
    } else if (flow_board() == Board::M500) {
        m5_mode(s.kind == UnitKind::M500Android);
    } else if (want_ == "install") {
        if (open == "install" || open == "reinstall" ||
            (up_open() && (up_tried() || (up_kind_ == "update" && mode == "normal"))))
            kind_ = open;
        else if (s.kind == UnitKind::Funeos && mode != "normal")
            return false;
        else if (s.kind == UnitKind::Fastboot && (last_close(j_) == "handed" || last_close(j_) == kRepick))
            return false;
        else
            start_flow(s.kind == UnitKind::Funeos ? up_kind_ : "install");
    } else if ((want == "r1" || want == "r3") && unlocking) {
        unlock_wait_ = true;
        return false;
    } else if (want == "r2" && (open == "install" || open == "reinstall") && j_.has("order")) {
        r2_refused_ = true;
        return false;
    } else if (open != want && s.kind == UnitKind::Funeos && mode == "recovery") {
        return false;
    } else {
        kind_ = want;
        if (open != want)
            j_.start(kind_, run_id_, io_.clock.unix_s());
        if (want == "r1" && s.kind == UnitKind::Fastboot && (open == "install" || open == "reinstall"))
            j_.add("from_install", open);
    }
    settle();
    return true;
}

void Flow::start_flow(const std::string& kind, const std::string& series)
{
    int64_t t = io_.clock.unix_s();
    if (kind_board(kind) == Board::A30) {
        kind_ = kind;
        j_.start(kind, run_id_, t);
        if (!series.empty())
            j_.add("series", series);
        const A30Release* r = kind == "a30-install" || kind == "a30-update" ? a30_release(series) : nullptr;
        if (r)
            j_.add("release", r->sha_hex + " " + r->version);
        return;
    }
    if (kind_board(kind) == Board::DX160) {
        kind_ = kind;
        j_.start(kind, run_id_, t);
        if (kind != "dx160-restore")
            j_.add("release", dx_.rel.sha_hex + " " + dx_.rel.version + " " + std::to_string(dx_.rel.seq));
        if (!dx_.expect.empty())
            j_.add("expect", dx_.expect);
        return;
    }
    if (kind_board(kind) == Board::M500) {
        kind_ = kind;
        j_.start(kind, run_id_, t);
        if (kind != "m500-restore")
            j_.add("release", m5_.rel.sha_hex + " " + m5_.rel.version + " " + std::to_string(m5_.rel.seq));
        return;
    }
    bool offer = !again_used() && last_close(j_) == (kind == "install" ? "went_back" : "crash_net");
    kind_ = kind;
    j_.start(kind, run_id_, t);
    j_.add("order", "recovery");
    if (offer) {
        j_.add("again", "1");
        j_.add("install_again", rel_->sha_hex + " " + std::to_string(t));
    }
}

std::string Flow::base_folder() const
{
    return !io_.folder.empty() && !other_set_ ? io_.folder : !j_.folder().empty() ? j_.folder() : default_folder(key_);
}

std::string Flow::refusal(const std::string& folder, const char* held, const std::string& tag, const std::string& bad)
{
    std::string other = io_.ui.other_folder(true);
    io_.log.add_folder(folder);
    io_.log.line(tag + (bad.empty() ? folder + " holds the backup of another player" : "cannot read " + bad));
    if (bad.empty())
        return fill(held, {folder, upper_first(other)});
    return bad == folder ? fill(kFolderOffline, {bad, other}) : fill(kFolderUnread, {bad, upper_first(other)});
}

bool Flow::before_mine(const SetDrop& d, const std::string& sub) const
{
    return journal_broken(j_) || sub == d.name(j_.get("before"));
}

void Flow::drop_before(const SetDrop& d, const std::string& sub)
{
    std::string dir = path_join(d.folder, sub), unit;
    auto names = [&](const Journal& j) {
        for (const auto& l : j.lines())
            if ((l.first == "stock" || l.first == "backup" || l.first == "recovery" ||
                 (l.first == "before" && &j != &j_)) &&
                d.name(l.second) == sub)
                return true;
        return false;
    };
    bool named = !d.form(sub) || d.folder.empty() || names(j_);
    if (read_file(path_join(d.folder, "unit.txt"), unit))
        named = named || ("\n" + unit).find("\nset " + sub + "\n") != std::string::npos;
    for (const std::string& k : d.others) {
        Journal o;
        std::string bad;
        if (!named && k != key_ && o.open(path_join(unit_dir(io_.data, k), kJournalFile), bad, false) &&
            (!o.folder().empty() ? o.folder() : default_folder(k)) == d.folder)
            named = names(o);
    }
    std::string set = std::string(d.tag) + "the update's before set " + dir;
    if (named) {
        io_.log.line(set + " stays: another record names it");
        return;
    }
    io_.log.line(d.drop(dir) ? std::string(d.tag) + "removed the update's before set " + dir
                             : set + " stays: it holds other files");
}

void Flow::settle()
{
    std::string base = base_folder();
    io_.log.add_folder(base);
    if (j_.folder() != base && kind_ != "update")
        j_.set_folder(base);
    std::string sub = j_.get("backup_sub");
    folder_ = sub.empty() ? base : path_join(base, sub);
    if (rel_ && want_ == "install" && flow_board() == Board::A105) {
        const A105Release& r = *rel_;
        std::string line = r.sha_hex + " " + r.version + " " + std::to_string(r.seq);
        if (j_.get("release") != line)
            j_.add("release", line);
    }
    io_.log.line("flow " + kind_ + " for " + key_);
}

bool Flow::a105_unit(Step& w)
{
    std::vector<std::string> dirs = {j_.folder()};
    if (folder_ != j_.folder())
        dirs.push_back(folder_);
    for (const std::string& d : dirs) {
        bool refused = false;
        std::string path = path_join(d, "unit.txt"), text = "key " + key_ + "\n", have;
        if (d.empty() || (read_file(path, have) && have == text))
            continue;
        if (make_dirs(d, true, d == default_folder(key_) ? Found::Own : Found::Keep, &refused) &&
            write_file(path, text, true))
            continue;
        io_.log.line("cannot write " + path + (refused ? " (owner only refused)" : ""));
        std::string other = io_.ui.other_folder(true);
        w = fail(refused ? fill(kFolderSaveDenied, {path, upper_first(other)}) : fill(kFolderSaveFailed, {path, other}),
                 "folder");
        return false;
    }
    return true;
}

bool Flow::again_used() const
{
    return rel_ && head_word(j_.kept("install_again")) == rel_->sha_hex;
}

Flow::Step Flow::unstarted(const Seen& s, const std::string& mode)
{
    if (unlock_wait_) {
        unlock_wait_ = false;
        wait_line(kUnlocking);
        return again(kSlowMs);
    }
    if (r2_refused_)
        return told(Outcome::Stopped, "not_installed", kStopNotYet, state_name());
    if (s.kind == UnitKind::Fastboot)
        return fb_later(s);
    mode_seen(mode);
    Adb a(usb_, io_.clock, io_.log);
    Step w;
    if (!adb_up(s, a, w, false))
        return w;
    if (mode == "recovery")
        return want_ == "install" ? rec_later(a) : rec_restore(a);
    if (mode == "setup" || mode == "format" || mode == "choice" || mode == "error")
        return setup_told(a);
    if (mode != "charger")
        return mode_unread(a, mode);
    if (sh_ok(a, "test -e " + run_file("funeos.chargewait")))
        wait_line(kCharging);
    else
        show(Gate::Charger);
    return again();
}

Flow::Step Flow::fb_later(const Seen& s)
{
    Fastboot fb(usb_, io_.clock, io_.log);
    UsbError e = fb.open(s.dev, false, serial_);
    if (e != UsbError::Ok)
        return open_failed(e, s.dev, fb.open_step());
    opened();
    Step w;
    if (!fb_ours(fb, s, w))
        return w;
    drop(Gate::PowerOff);
    none_line(kAfterWrites);
    fb.reboot();
    fb.close();
    return again();
}

Flow::Step Flow::rec_later(Adb& a)
{
    RecView v = rec_view(a);
    if (!v.read)
        return told(Outcome::Stopped, "show_unread", misc_words(v), state_name());
    if (v.record && v.kind == instwords::kInstall && v.install.empty()) {
        wait_line("funeOS is starting.");
        return again();
    }
    if (v.install.rfind(instwords::kExit, 0) == 0) {
        wait_line(kAfterWrites);
        return again();
    }
    if (v.kept) {
        show(Gate::ToFastboot);
        return again();
    }
    if (rec_busy(v)) {
        wait_line(kInstalling);
        return again();
    }
    bool repick = io_.version_pick == VersionPick::Older;
    if (v.record && v.kind == instwords::kInstall && v.state == instwords::kArmed && v.sha != rel_->sha_hex &&
        last_close(j_) == "handed" && !repick)
        return done("handed", hand_page());
    std::string cmdline;
    sh_cat(a, "/proc/cmdline", cmdline);
    Orientation f = Orientation::funeos_on(cmdline_value(cmdline, "androidboot.slot_suffix"));
    bool mine = rec_mine(v, f) && v.seq_ok && v.seq == rel_->seq;
    bool split = false;
    std::string why;
    bool read = live_split(a, split, why);
    if (!mine) {
        if (!read)
            return io_.ui.cancelled() ? cancelled()
                                      : told(Outcome::Failed, "error",
                                             "The player's partition table did not read (" + why + ").", state_name());
        if (repick || (split && !v.record)) {
            start_flow("reinstall");
            settle();
            return j_.add("run", run_id_ + " " + unix_text()) && (split || j_.add("unsplit")) ? now()
                                                                                              : journal_failed();
        }
        std::string older = v.seq_ok ? older_stop(*rel_, v.seq) : "";
        if (!older.empty())
            return told(Outcome::Stopped, "older", older, state_name());
    }
    start_flow("install");
    settle();
    if (!j_.add("run", run_id_ + " " + unix_text()) || (!mine && !j_.add("to_fastboot")) ||
        (split && !j_.add("split")))
        return journal_failed();
    return now();
}

Flow::Step Flow::rec_restore(Adb& a)
{
    RecView v = rec_view(a);
    if (!v.read)
        return told(Outcome::Stopped, "show_unread", misc_words(v), state_name());
    if (v.record && v.kind == instwords::kInstall)
        return told(Outcome::Stopped, "not_installed", kStopNotYet, state_name());
    kind_ = want_ == "ra" ? "r2" : want_;
    j_.start(kind_, run_id_, io_.clock.unix_s());
    settle();
    if (!j_.add("run", run_id_ + " " + unix_text()))
        return journal_failed();
    return now();
}

bool Flow::handed_last() const
{
    bool handed = false;
    for (const auto& l : j_.lines()) {
        std::string kind = head_word(l.second);
        if (l.first == "flow" && (kind == "install" || kind == "reinstall"))
            handed = false;
        if (l.first == "handed")
            handed = true;
    }
    return handed;
}

Flow::Step Flow::setup_told(Adb& a)
{
    std::string out;
    int rc = -1;
    if (!sh(a, "cat " + run_file("funeos.setup"), out, rc))
        return flow_fail("funeOS on the player did not report its setup (" + a.error() + ").");
    std::string st = rc == 0 ? first_line(out) : "";
    if (st.empty())
        return bounded_wait("setup", kStartMs, "funeOS is preparing its setup.",
                            "funeOS on the player did not report its setup in 40 s.");
    wait_done("setup");
    if (st == "choice" || st.rfind("error", 0) == 0)
        return told(Outcome::Stopped, "setup",
                    "The player's setup stopped (" + st + "). " + io_.ui.restore_android() + " or " + rerun_word() +
                        ".",
                    "funeOS is on the player, but its setup did not finish.");
    return told(Outcome::Done, "setup", kSettingUp, "funeOS is setting up on the player.");
}

std::string Flow::unix_text() { return std::to_string(io_.clock.unix_s()); }

Orientation Flow::recorded() const { return Orientation::parse(j_.get("orientation")); }

std::string Flow::model() const
{
    std::string m = j_.get("model");
    return m.empty() ? j_.kept("model") : m;
}

const StockModel* Flow::rows() const { return io_.stock.find(model()); }

bool Flow::flash_done() const
{
    std::string f = j_.get("flash_F");
    return f.rfind("done ", 0) == 0 && rel_ && f.substr(5) == rel_->sha_hex;
}

bool Flow::stock_seen(const Orientation& o) const
{
    if (j_.kept("unit") != key_)
        return false;
    std::string orient, seen;
    for (const auto& l : j_.lines()) {
        if (l.first == "flow")
            orient.clear();
        if (l.first == "orientation")
            orient = l.second;
        if (l.first == "stock_S")
            seen = orient;
    }
    Orientation s = Orientation::parse(seen);
    return s.valid() && s.s() == o.s();
}

bool Flow::after_wipe() const { return j_.has("unlock_start") || j_.has("gpt_written") || j_.has("locked"); }

Flow::StockProps Flow::props(Adb& a)
{
    StockProps p;
    const std::pair<const char*, std::string*> reads[] = {
        {"ro.product.vendor.name", &p.model}, {"ro.build.display.id", &p.version},
        {"ro.boot.slot_suffix", &p.slot},     {"ro.serialno", &p.serial},
        {"ro.boot.flash.locked", &p.locked},  {"sys.oem_unlock_allowed", &p.oem}};
    for (const auto& r : reads) {
        std::string out;
        int rc = -1;
        bool ran = sh(a, std::string("getprop ") + r.first, out, rc);
        if (!ran || rc != 0) {
            p.failed = true;
            p.lost = !ran ? a.error() : std::string("getprop ") + r.first + " exit " + std::to_string(rc);
            break;
        }
        *r.second = trimmed(out);
    }
    reads_.push_back("android " + p.model + " " + p.version + " slot " + p.slot + " locked " + p.locked + " oem " + p.oem);
    return p;
}

Flow::Step Flow::dispatch(const Seen& s)
{
    seen_ = true;
    none_since_ = 0;
    drop(Gate::Plug);
    drop(Gate::OtherBoard);
    if (s.kind != UnitKind::Funeos)
        loader_at_ = 0;
    Board board = unit_board(s.kind);
    if (board == Board::A30)
        return a30_step(s);
    drop(Gate::One);
    if (board == Board::DX160)
        return dx160_step(s);
    if (board == Board::M500)
        return m500_step(s);
    if (want_ == "install" && !(io_.a105 && io_.a105->any()))
        return told(Outcome::Failed, "release", io_.a105_why, state_name());
    if (kind_ == "update" && s.kind == UnitKind::FuneosNoAdb)
        return up_step(s);
    if (kind_.empty() && s.kind == UnitKind::FuneosNoAdb && want_ == "install" && !s.dev.iface(0xff, 0x42, 0x01)) {
        show(Gate::UsbDebug);
        return again();
    }
    rec_keys_ = s.kind == UnitKind::FuneosNoAdb && want_ == "install";
    if (rec_keys_) {
        show(Gate::ToRecovery);
        return again();
    }
    if (s.kind == UnitKind::FuneosNoAdb)
        return stop("noadb", std::string(kNoAdbNote) + ". Then " + rerun_word() + ".");
    if (!bound_ || kind_.empty()) {
        std::string serial = s.dev.serial, fmode;
        if (!serial.empty() && s.dev.id == noserial_id_)
            noserial_id_.clear();
        if (serial.empty() && s.kind == UnitKind::Fastboot) {
            if (s.dev.id != noserial_id_) {
                noserial_id_ = s.dev.id;
                noserial_at_ = io_.clock.now_ms();
            }
            if (io_.clock.now_ms() - noserial_at_ < (uint64_t)kUnlockWaitS * 1000) {
                wait_line(kBusyNoSerial);
                return again(kSlowMs);
            }
            if (bound_ && !j_.flow_open())
                return told(Outcome::Failed, "error", no_serial_text(s.dev), state_name());
        }
        if (serial.empty() && s.kind == UnitKind::StockMtp) {
            show(after_wipe() ? Gate::AndroidSetup : Gate::Prepare);
            return again();
        }
        if (serial.empty() && s.kind == UnitKind::StockAdb) {
            Adb a(usb_, io_.clock, io_.log);
            Step w;
            if (!adb_up(s, a, w, true))
                return w;
            bool ours = adb_ours(a, s, w, &serial);
            a.close();
            if (!ours)
                return w;
        }
        if (s.kind == UnitKind::Funeos) {
            Adb a(usb_, io_.clock, io_.log);
            Step w;
            if (!adb_up(s, a, w, false))
                return w;
            std::string cmdline, mode;
            int rc = -1;
            bool ran = sh(a, "cat /proc/cmdline", cmdline, rc);
            std::string unread = !ran ? a.error() : "exit " + std::to_string(rc);
            sh_cat(a, run_file("funeos.mode"), mode);
            if (want_ == "install")
                fune_ = funeos_read(a);
            a.close();
            if (a.restarted())
                return session_lost(s);
            if (!ran || rc != 0)
                return fail(std::string(kNoCmdline) + " (" + unread + ").");
            serial = cmdline_value(cmdline, "androidboot.serialno");
            if (serial.empty())
                return fail(kNoCmdlineSerial);
            fmode = !cmdline_has(cmdline, "skip_initramfs")                      ? "recovery"
                    : cmdline_value(cmdline, "androidboot.mode") == "charger" ? "charger"
                                                                               : first_line(mode);
        }
        if (serial.empty())
            return fail(no_serial_text(s.dev));
        bool restore = want_ == "r1" || want_ == "r2" || want_ == "r3" || want_ == "ra";
        std::string bad;
        if (restore && !other_set_ && !io_.folder.empty() && holds_other(io_.folder, serial, &bad)) {
            if (!bad.empty())
                return told(Outcome::Stopped, "folder", refusal(io_.folder, kA30OtherFolder, "", bad), state_name());
            other_set_ = true;
            io_.log.line(kSetLog + io_.folder, true);
        }
        if (!bound_) {
            serial_ = serial;
            Step w;
            if (!bind(serial, w))
                return w;
        }
        if (want_ == "install" && s.kind == UnitKind::Funeos && fmode == "normal") {
            Step w;
            if (!up_choose(w))
                return w;
        }
        bool own = (up_kind_ == "update" && fmode == "normal") || (up_open() && up_tried());
        std::string base = base_folder();
        if (!own && !base.empty() && holds_other(base, key_, &bad))
            return told(Outcome::Stopped, "folder",
                        refusal(base, flow_wrote() ? kFolderOther : kA30OtherFolder, "", bad), state_name());
        Step w;
        if (!begin(s, fmode, w))
            return unstarted(s, fmode);
        if (!j_.add("run", run_id_ + " " + unix_text()))
            return journal_failed();
        if ((kind_ == "install" || kind_ == "reinstall") && !j_.has("order"))
            return begin_again("old_journal", kOldJournal);
    }
    if (s.kind == UnitKind::StockMtp || s.kind == UnitKind::StockRecovery) {
        Step w;
        if (!seen_outside(w, nullptr))
            return w;
    }
    if (kind_ == "r1" || kind_ == "r2" || kind_ == "r3")
        return restore_dispatch(s);
    if (kind_ == "update")
        return up_step(s);
    switch (s.kind) {
    case UnitKind::StockMtp:
        show(after_wipe() ? Gate::AndroidSetup : Gate::Prepare);
        return again();
    case UnitKind::StockRecovery:
        show(Gate::Wipe);
        return again();
    case UnitKind::StockAdb:
        return stock_step(s);
    case UnitKind::Fastboot:
        return fastboot_step(s);
    case UnitKind::Funeos:
        return funeos_step(s);
    case UnitKind::FuneosNoAdb:
    case UnitKind::A30Sony:
    case UnitKind::A30Funeos:
    case UnitKind::A30Download:
    case UnitKind::A40Sony:
    case UnitKind::A40Funeos:
    case UnitKind::A50Sony:
    case UnitKind::A50Funeos:
    case UnitKind::DX160Android:
    case UnitKind::DX160Mtp:
    case UnitKind::DX160Funeos:
    case UnitKind::DX160Loader:
    case UnitKind::DX160Maskrom:
    case UnitKind::M500Android:
    case UnitKind::M500Fastboot:
    case UnitKind::M500Init:
    case UnitKind::None:
        break;
    }
    return again();
}

Flow::Step Flow::stock_step(const Seen& s)
{
    Adb a(usb_, io_.clock, io_.log);
    Step w;
    if (!adb_up(s, a, w, true))
        return w;
    StockProps p = props(a);
    if (p.failed) {
        if (a.restarted() || sh_text(a, "echo ok") != "ok")
            return session_lost(s);
        return fail("Android on the player did not answer (" + p.lost + ").");
    }
    unread_ = 0;
    unanswered_ = 0;
    if (p.model.empty() || p.slot.empty())
        return stop("props", std::string("Android on the player reports no ") +
                                 (p.model.empty() ? "model name" : "active system") + ".");
    if (!model_known(p.model))
        return stop("model", model_note(p.model));
    const StockModel* m = io_.stock.find(p.model);
    if (!m || m->version.empty() || m->relock.empty())
        return stop("rows", "There is no data for this NW-A105 model.");
    if (kind_ == "install" && !j_.has("preflight") && last_close(j_) == "handed")
        return stop("went_back", again_used() ? std::string(kStopWentBackAgain)
                                              : fill(kStopNotInstalled, {upper_first(rerun_word())}));
    Orientation run = Orientation::stock_on(p.slot);
    Orientation rec = recorded();
    if (!run.valid())
        return fail("Android reports no active system ('" + p.slot + "').");
    if (rec.valid() && run.s() != rec.s()) {
        std::string was = head_word(j_.get("stock_S"));
        if (version_ok(was) && version_ok(p.version) && version_cmp(p.version, was) > 0 && !j_.has("unlock_start"))
            return j_.has("fb_write") ? stop("outside_update", fill(kStopOutsideUpdate, {rerun_word()}))
                                      : begin_again("outside_update", kOutsideUpdate);
        none_line(kToLoader);
        a.reboot_bootloader();
        return again();
    }
    if (flash_done() || j_.has("recovery_seen")) {
        bool explained = j_.has("again") || again_used();
        if (j_.has("recovery_seen"))
            return stop("went_back", explained ? std::string(kStopWentBackAgain)
                                               : fill(kStopNotInstalled, {upper_first(rerun_word())}));
        if (j_.has("bounce"))
            return stop("went_back", explained ? std::string(kStopWentBackAgain)
                                               : fill(kStopWentBack, {upper_first(rerun_word())}));
        j_.add("bounce", unix_text());
        none_line(kToLoader);
        a.reboot_bootloader();
        return again();
    }
    if (p.oem == "0" && p.locked != "0" && !j_.has("unlock_done")) {
        show(Gate::OemUnlock);
        return again(kSlowMs);
    }
    if (oem_wait_) {
        if (p.oem != "1") {
            show(Gate::OemUnlock);
            return again(kSlowMs);
        }
        oem_wait_ = false;
    }
    if (!j_.has("preflight"))
        return preflight(a, p, run);
    if (!j_.has("card") || j_.later("card_drop", "card"))
        return card_step(a, false);
    if (kind_ == "reinstall") {
        none_line(kToLoader);
        a.reboot_bootloader();
        return again();
    }
    std::string ch = j_.get("choices"),
                erases = p.locked == "0" ? "the storage setup on the player" : "unlocking the bootloader";
    bool internal = false;
    PartSet parts = PartSet::Small;
    if (ch.empty()) {
        Choices c;
        c.folder = folder_;
        std::vector<std::string> notes;
        std::string mn = model_note(p.model);
        if (!mn.empty())
            notes.push_back(mn);
        notes.push_back(kOneCopyReplaced);
        if (!io_.ui.choose(c, notes))
            return cancelled();
        if (!c.internal &&
            !io_.ui.ask(Ask::NoInternal, "The internal storage is not backed up, and " + erases + " erases it."))
            return now();
        if (c.parts == PartSet::None &&
            !io_.ui.ask(Ask::NoParts, "No partition backup is made, only the partition table."))
            return now();
        std::string chosen = c.folder.empty() ? "" : absolute_path(c.folder);
        io_.log.add_folder(chosen.empty() ? c.folder : chosen);
        if (!c.folder.empty() && chosen.empty())
            return stop("folder", fill(kFolderNoPath, {c.folder, upper_first(io_.ui.other_folder(true))}));
        std::string bad;
        if (!chosen.empty() && holds_other(chosen, key_, &bad))
            return stop("folder", refusal(chosen, kFolderOther, "", bad));
        if (!chosen.empty() && chosen != absolute_path(folder_)) {
            folder_ = chosen;
            j_.set_folder(folder_);
        }
        if (file_exists(path_join(folder_, "internal.txt")) || file_exists(path_join(folder_, "parts.txt"))) {
            std::string sub = utc_stamp(io_.clock.unix_s());
            j_.add("backup_sub", sub);
            folder_ = path_join(folder_, sub);
        }
        j_.add("choices", std::string(c.internal ? "on" : "off") + " " + part_set_name(c.parts));
        return now();
    }
    if (!choices_parse(ch, internal, parts))
        return fail(choices_damaged(ch, j_), "journal");
    if (internal && !walked_ && !j_.has("internal")) {
        wait_line(kReadingInternal);
        if (!walk_internal(a, w))
            return w;
    }
    if (!j_.has("space")) {
        const StockModel* r = rows();
        uint64_t need = (internal ? total_bytes(walk_) : 0) + kSpaceSpare + (r ? part_estimate(*r, parts) : 0);
        std::string why;
        bool read = false;
        if (!space_gate(need, read, why) && read)
            return again(kSpaceMs);
        if (!read)
            return fail("The free space on " + folder_ + " did not read (" + why +
                            "). Use another backup folder, then " + rerun_word() + ".",
                        "folder");
        j_.add("space", "ok");
    }
    if (!a105_unit(w))
        return w;
    if (internal && !j_.has("internal")) {
        Step c = copy_internal(a);
        if (c.kind != 1)
            return c;
    }
    if (!internal && !j_.has("internal"))
        j_.add("internal", "skip");
    if (!j_.has("to_fastboot")) {
        if (!io_.ui.ask(Ask::Erase, fill(kEraseAsk, {upper_first(erases)})))
            return cancelled();
        if (!j_.add("to_fastboot"))
            return journal_failed();
    }
    none_line(kToLoader);
    a.reboot_bootloader();
    return again();
}

bool Flow::walk_internal(Adb& a, Step& w)
{
    std::string why;
    bool full = false;
    if (!walked_ && !walk_tree(a, kSdcard, walk_, why, full, [&] { return io_.ui.cancelled(); })) {
        if (full)
            io_.log.line("internal storage: " + why);
        w = io_.ui.cancelled() ? cancelled()
            : full             ? stop("internal_full", fill(kInternalFull, {rerun_word()}))
                               : stop("internal_read", "The player's internal storage could not be listed (" + why +
                                                           "). " + upper_first(rerun_word()) +
                                                           ", then back up again or choose not to back up the internal "
                                                           "storage.");
        return false;
    }
    if (!walked_ && !why.empty())
        io_.log.line("internal storage: " + why);
    walked_ = true;
    return true;
}

Flow::Step Flow::copy_internal(Adb& a)
{
    Step w;
    if (!walk_internal(a, w))
        return w;
    uint64_t total = total_bytes(walk_), said = io_.clock.now_ms() + 1;
    auto copied_line = [&](uint64_t n) {
        uint64_t all = std::max(total, n);
        wait_line(fill(kFilesCopying, {std::to_string((n + kMb / 2) / kMb),
                                       std::to_string(all ? std::max<uint64_t>(1, (all + kMb / 2) / kMb) : 0)}));
    };
    copied_line(0);
    BackupIo b{a, io_.clock, io_.log, folder_, [&] { return io_.ui.cancelled(); },
               [&](uint64_t n, uint64_t) {
                   uint64_t t = io_.clock.now_ms() + 1;
                   if (t - said < kProgressMs)
                       return;
                   said = t;
                   copied_line(n);
               }};
    InternalResult r = backup_internal(b, walk_);
    if (r.stopped)
        return cancelled();
    if (!r.ok)
        return fail("The internal storage backup stopped (" + r.why + ").",
                    r.why.rfind("cannot ", 0) == 0 ? "folder" : "error");
    copied_line(r.bytes);
    std::string list = "These files on the player did not copy, or could not be checked:\n";
    for (size_t i = 0; i < r.unverified.size() && i < kListShown; i++)
        list += r.unverified[i] + "\n";
    if (r.unverified.size() > kListShown)
        list += "and " + std::to_string(r.unverified.size() - kListShown) + " more.\n";
    if (!r.unverified.empty())
        io_.log.line("internal storage backup: " + std::to_string(r.unverified.size()) +
                     " files did not copy or did not check");
    list += "Nothing on the player was changed.";
    if (!r.unverified.empty() && !io_.ui.ask(Ask::Unreadable, list))
        return cancelled();
    j_.add("internal", "done " + std::to_string(r.files) + " " + std::to_string(r.bytes) + " " + r.manifest_sha);
    j_.copy();
    return now();
}

Flow::Step Flow::preflight(Adb& a, const StockProps& p, const Orientation& run)
{
    const StockModel* m = io_.stock.find(p.model);
    if (!version_ok(p.version))
        return fail("Android reports an unknown version ('" + p.version + "').");
    int c = version_cmp(p.version, m->version);
    if (j_.has("again")) {
        Orientation kept = Orientation::parse(j_.kept("orientation"));
        if (kept.valid() && kept != run)
            return begin_again("outside_update", kOutsideUpdate);
        if (!j_.kept("model").empty() && j_.kept("model") != p.model)
            return begin_again("model_changed", "The model of this player changed (" + p.model + ")");
    }
    if (!recorded().valid()) {
        j_.add("orientation", run.text());
        j_.add("model", p.model);
        j_.add("stock_S", p.version + " " + unix_text());
    }
    std::string done = sh_text(a, "getprop sys.boot_completed");
    if (done != "1") {
        uint64_t now = io_.clock.now_ms() + 1;
        if (!boot_wait_at_)
            boot_wait_at_ = now;
        if (now - boot_wait_at_ < kBootWaitMs) {
            wait_line("Android is starting.");
            return again(kSlowMs);
        }
        boot_wait_at_ = 0;
        return fail("Android on the player did not finish starting in 10 minutes ('" + done +
                    "'). Restart the player and " + rerun_word() + ".");
    }
    boot_wait_at_ = 0;
    std::string out, level, first;
    int rc = -1;
    bool ran = sh(a, "dumpsys battery", out, rc) && rc == 0;
    for (const std::string& l : lines_of(out)) {
        std::string tl = trimmed(l);
        if (first.empty() && !tl.empty())
            first = tl;
        if (tl.rfind("level:", 0) == 0)
            level = trimmed(tl.substr(6));
    }
    Step bw;
    if (!battery_ok(ran ? battery_level(level) : -1,
                    "dumpsys battery: " + (ran && !first.empty() ? first : "exit " + std::to_string(rc)), bw))
        return bw;
    if (j_.has("again")) {
        std::string ch = j_.kept("choices");
        bool internal = false;
        PartSet ps = PartSet::Small;
        if (ch.empty())
            note(kNoChoice);
        else if (!choices_parse(ch, internal, ps))
            return fail(choices_damaged(ch, j_), "journal");
        j_.add("choices", std::string("off ") + part_set_name(ps));
        j_.add("space", "ok");
        j_.add("internal", "skip");
    }
    if (!j_.add("preflight", "done"))
        return journal_failed();
    sony_noted_ = c != 0 && !m->has(p.version);
    if (sony_noted_)
        note(fill(kVersionNote, {p.version}));
    return now();
}

std::string Flow::card_names(const Release& r)
{
    return std::string(kA105Board.file) + (r.sig.empty() ? "" : std::string(" and ") + kA105Board.sig);
}

Flow::Step Flow::card_step(Adb& a, bool funeos)
{
    bool ready = true, stuck = false, exrw = false;
    std::string type, dir = card_dir(a, funeos, ready, stuck, type, exrw);
    if (lost())
        return reconnect();
    if (stuck)
        return bounded_wait("card_write", kStartMs, kCardCheck,
                            type.empty() ? fill(kCardUnmounted, {rerun_word()})
                                         : fill(kCardNoWrite, {io_.ui.retry(true)}));
    wait_done("card_write");
    if (dir.empty()) {
        uint64_t sig = 0;
        file_size(rel_->sig, sig);
        present(Gate::CardFile, gate_text(Gate::CardFile, {std::to_string((rel_->size + sig + kMb - 1) / kMb)}));
        return again(kSlowMs);
    }
    if (!ready)
        return bounded_wait("card", kBootWaitMs, kCardCheck,
                            "The player is still checking its microSD card after 10 minutes.");
    wait_done("card");
    std::string why = card_files(a, dir);
    if (lost())
        return reconnect();
    if (!why.empty() && io_.ui.cancelled())
        return cancelled();
    if (why.empty()) {
        drop(Gate::CardFile);
        return j_.add("card", "ok " + dir) ? now() : journal_failed();
    }
    io_.log.line("the card: " + why);
    if (type == "exfat" && !exrw)
        return stop("card_exfat", fill(kCardExfat, {dir_of(rel_->upt), rerun_word(), card_names(*rel_)}));
    if (type == "exfat")
        io_.log.line("the card: exfat, and funeOS on the player writes exfat (/etc/funeos/exfat.rw)");
    if (j_.get("card_pushed") == rel_->sha_hex)
        return stop("card_copy", fill(kCardNotCopied, {why, io_.ui.retry(true)}));
    return card_push(a, dir);
}

std::string Flow::card_dir(Adb& a, bool funeos, bool& ready, bool& stuck, std::string& type, bool& exrw)
{
    ready = true;
    stuck = false;
    exrw = false;
    type.clear();
    if (funeos) {
        std::string out, files;
        for (const char* f : {"funeos.fatck", "funeos.fatfix", "funeos.mkfs", "funeos.sdrel"})
            files += " " + run_file(f);
        int rc = -1;
        std::string cmd = "for b in /sys/block/mmcblk*; do case $(readlink $b) in */" + std::string(kCardHost) +
                          "/*) echo dev ;; esac; done; grep -q ' " + kFuneosCard + " [^ ]* rw,' /proc/mounts" +
                          " && echo rw; sed -n 's|^[^ ]* " + kFuneosCard + " \\([^ ]*\\) .*|type \\1|p' /proc/mounts" +
                          "; test -f /etc/funeos/exfat.rw && echo exrw; ls" + files +
                          " 2> /dev/null | grep -q . && echo job; true";
        bool ran = sh(a, cmd, out, rc);
        if (!ran || rc != 0) {
            io_.log.line("the card: " + (ran ? "exit " + std::to_string(rc) : a.error()));
            return "";
        }
        bool dev = false, rw = false, job = false, marker = false;
        for (const std::string& l : lines_of(out)) {
            std::string t = trimmed(l);
            dev = dev || t == "dev";
            rw = rw || t == "rw";
            job = job || t == "job";
            marker = marker || t == "exrw";
            if (t.rfind("type ", 0) == 0)
                type = t.substr(5);
        }
        bool held_ro = type == "exfat" && !marker;
        ready = (rw || held_ro) && !job;
        stuck = dev && !rw && !held_ro && !job;
        exrw = marker;
        return dev ? kFuneosCard : "";
    }
    std::vector<SyncEnt> ents;
    if (!a.sync_start()) {
        io_.log.line("the card: " + a.error());
        return "";
    }
    bool listed = a.list(kStorage, ents);
    a.sync_end();
    if (!listed)
        io_.log.line(std::string("the card: ") + kStorage + ": " + a.error());
    for (const SyncEnt& e : ents)
        if (listed && (e.mode & 0170000) == 0040000 && e.name != "emulated" && e.name != "self") {
            std::string vold = sh_text(a, "grep -F " + quoted(" /mnt/media_rw/" + e.name + " ") + " /proc/mounts");
            io_.log.line("the card: " + e.name + " mounts " + journal_shown(vold));
            return std::string(kStorage) + "/" + e.name;
        }
    return "";
}

Flow::Step Flow::card_push(Adb& a, const std::string& dir)
{
    const std::string retry = io_.ui.retry(true);
    const std::string names[2] = {dir + "/" + kA105Board.file, dir + "/" + kA105Board.sig};
    const std::string files[2] = {rel_->upt, rel_->sig};
    const int count = rel_->sig.empty() ? 1 : 2;
    uint64_t sizes[2] = {rel_->size, 0}, kb = 0, card_kb = 0, freed = 0, done = 0, said = 0;
    if (count == 2 && !file_size(rel_->sig, sizes[1]))
        return fail(rel_->sig + " did not read.");
    std::string out, fs, blocks, used, avail, why;
    int rc = -1;
    bool ran = sh(a, "df -k " + quoted(dir), out, rc);
    std::vector<std::string> rows = lines_of(out);
    std::istringstream last(rows.empty() ? "" : rows.back());
    if (!ran || rc != 0 || !(last >> fs >> blocks >> used >> avail) || !fb_number(avail, kb) ||
        !fb_number(blocks, card_kb))
        return lost() ? reconnect()
                      : fail("The free space on the player's microSD card did not read (" +
                             (!ran ? a.error() : "df -k " + dir + ": exit " + std::to_string(rc)) + ").");
    if (!a.sync_start())
        return lost() ? reconnect() : stop("card_copy", fill(kCardNotCopied, {a.error(), retry}));
    for (int i = 0; i < 2; i++) {
        SyncStat st;
        if (a.stat(names[i], st) && (st.mode & 0170000) == 0100000)
            freed += st.size;
    }
    a.sync_end();
    uint64_t total = sizes[0] + sizes[1], want = total > freed ? total - freed : 0;
    if (card_kb * 1024 < total)
        return stop("card_small", fill(kCardSmall, {std::to_string((total + kMb - 1) / kMb),
                                                    std::to_string(card_kb * 1024 / kMb), rerun_word()}));
    if (kb * 1024 < want)
        return stop("card_space", fill(kCardSpace, {std::to_string((want + kMb - 1) / kMb),
                                                    std::to_string(kb * 1024 / kMb), rerun_word()}));
    std::string rm = "rm -f";
    for (const std::string& n : names)
        rm += " " + quoted(n) + " " + quoted(n + ".part");
    ran = sh(a, rm, out, rc);
    if (!ran || rc != 0)
        why = !ran ? a.error() : "rm -f: exit " + std::to_string(rc);
    const std::string parts[2] = {names[0] + ".part", names[1] + ".part"};
    if (why.empty())
        why = send_files(a, parts, files, count, 0644, kPushChunk, [&](uint64_t n) {
            done += n;
            uint64_t t = io_.clock.now_ms() + 1;
            if (!said || t - said >= kProgressMs || done == total) {
                said = t;
                wait_line(fill(kCardCopying, {std::to_string((done + kMb / 2) / kMb),
                                              std::to_string((total + kMb / 2) / kMb)}));
            }
        });
    if (lost())
        return reconnect();
    if (!why.empty() && io_.ui.cancelled())
        return cancelled();
    ran = why.empty() && sh(a, move_files(parts, names, count), out, rc);
    if (why.empty() && (!ran || rc != 0))
        why = !ran ? a.error() : "mv: exit " + std::to_string(rc);
    if (lost())
        return reconnect();
    if (!why.empty())
        return stop("card_copy", fill(kCardNotCopied, {why, retry}));
    return j_.add("card_pushed", rel_->sha_hex) ? now() : journal_failed();
}

std::string Flow::card_files(Adb& a, const std::string& dir)
{
    uint64_t sizes[2] = {rel_->size, 0};
    file_size(rel_->sig, sizes[1]);
    const std::string paths[2] = {dir + "/" + kA105Board.file, dir + "/" + kA105Board.sig};
    const std::string shas[2] = {rel_->sha_hex, sha256_file(rel_->sig)};
    return check_files(a, paths, sizes, shas, rel_->sig.empty() ? 1 : 2, [](uint64_t) {});
}

std::string Flow::send_files(Adb& a, const std::string* dest, const std::string* src, int n, uint32_t mode,
                             size_t chunk, const std::function<void(uint64_t)>& sent)
{
    if (!a.sync_start())
        return a.error();
    std::string why;
    for (int i = 0; i < n && why.empty(); i++) {
        FILE* f = open_file(src[i], "rb");
        if (!f) {
            why = src[i] + " did not open";
            break;
        }
        bool ok = a.send(dest[i], mode, (uint32_t)io_.clock.unix_s(), [&](std::string& c) {
            if (io_.ui.cancelled())
                return false;
            c.resize(chunk);
            c.resize(fread(&c[0], 1, c.size(), f));
            sent(c.size());
            return !ferror(f);
        });
        fclose(f);
        if (!ok)
            why = a.error();
    }
    a.sync_end();
    return why;
}

bool Flow::sig_missing(Adb& a, const Release& r, const UptBoard& b, const char* seq_file, Step& w)
{
    uint64_t seq = 0;
    if (!r.sig.empty() || !fb_number(sh_text(a, "cat " + quoted(seq_file)), seq) || !seq || seq >= kSigInsideSeq)
        return false;
    w = told(Outcome::Stopped, "release", fill(kSigMissing, {b.file, b.sig, rerun_word()}), state_name());
    return true;
}

std::string Flow::move_files(const std::string* from, const std::string* to, int n)
{
    std::string cmd;
    for (int i = 0; i < n; i++)
        cmd += "mv " + quoted(from[i]) + " " + quoted(to[i]) + " && ";
    return cmd + "sync";
}

std::string Flow::check_files(Adb& a, const std::string* path, const uint64_t* size, const std::string* sha, int n,
                              const std::function<void(uint64_t)>& read)
{
    if (!a.sync_start())
        return a.error();
    std::string why;
    for (int i = 0; i < n && why.empty(); i++) {
        SyncStat st;
        if (!a.stat(path[i], st)) {
            why = path[i] + ": " + a.error();
            break;
        }
        if ((st.mode & 0170000) != 0100000 || st.size != (uint32_t)size[i]) {
            why = path[i] + " is missing or of another size";
            break;
        }
        sig::Sha256 h;
        uint64_t took = 0;
        bool over = false;
        if (!a.recv(path[i], [&](const uint8_t* p, size_t k) {
                over = k > size[i] - took;
                if (over)
                    return false;
                took += k;
                h.add(p, k);
                read(k);
                return true;
            }, adb_rate_ms(kAdbMsgMs, size[i]), [&] { return io_.ui.cancelled(); })) {
            why = over ? path[i] + " is not this release's" : path[i] + ": " + a.error();
            break;
        }
        uint8_t got[32];
        h.end(got);
        if (took != size[i] || hex(got, sizeof got) != sha[i])
            why = path[i] + " is not this release's";
    }
    a.sync_end();
    return why;
}

Flow::Step Flow::fastboot_step(const Seen& s)
{
    bool busy = journal_unlock_running(j_);
    Fastboot fb(usb_, io_.clock, io_.log);
    UsbError e = fb.open(s.dev, busy, serial_);
    if (e != UsbError::Ok)
        return open_failed(e, s.dev, fb.open_step());
    opened();
    if (busy)
        return busy_unlock(fb, s);
    Step w;
    if (!fb_ours(fb, s, w))
        return w;
    if (fb_blocked())
        return leave_blocked(fb);
    FbReply u = fb.getvar("unlocked");
    if (!u.ok()) {
        if (u.status == FbStatus::Bad || u.status == FbStatus::Data)
            return desync(fb, "getvar:unlocked: " + fb_reply_text(u), false);
        if (u.status != FbStatus::Fail)
            return fb_fault(fb);
        std::string stay = loader_end(fb);
        fb.close();
        return fail("The player's bootloader did not report its lock state (" + journal_shown(u.text) + ")." + stay);
    }
    std::string unlocked = u.text;
    drop(Gate::PowerOff);
    if ((kind_ == "install" && !j_.has("to_fastboot")) ||
        (j_.later("card_drop", "card") && !journal_wrote_funeos(j_))) {
        none_line("");
        fb.reboot();
        fb.close();
        return again();
    }
    Orientation o = recorded();
    Step pw;
    if (!parts_present(fb, unlocked == "yes", pw))
        return pw;
    if (unlocked == "no") {
        if (kind_ == "reinstall")
            return fail("The player's bootloader is locked.");
        return unlock(fb, o);
    }
    if (unlocked != "yes")
        return fail("The player's bootloader reports an unknown lock state (" + unlocked + ").");
    if (!j_.has("unlock_done"))
        j_.add("unlock_done", unix_text());
    if (!o.valid()) {
        fb.reboot();
        fb.close();
        return again();
    }
    if (!flash_done())
        return flash_f(fb, o);
    if (j_.has("bounce") && !j_.has("recovery_seen") && !j_.has("bounce_read"))
        return bounce_step(fb, o);
    none_line(kAfterWrites);
    fb.reboot();
    fb.close();
    return again();
}

Flow::Step Flow::bounce_step(Fastboot& fb, const Orientation& o)
{
    FState f = read_f_state(fb, o);
    if (fb.tainted())
        return fb_fault(fb);
    bool f_active = slot_index(f.current) == o.f(), s_active = slot_index(f.current) == o.s();
    if (f.ok && !f_active && !s_active)
        f.why = "current-slot: " + f.current;
    if (!f.ok || !f.why.empty())
        return slot_state(f.why);
    j_.add("bounce_read", f_state_text(f));
    std::string active = "active slot " + journal_shown(f.current), vars = f_state_words(f, o), cause;
    if (f_active)
        cause = "The player's loader now reads the copy funeOS was written to as the active one (" + vars + "; " +
                active + "). The player stays in its loader.";
    else if (f.unbootable != "no")
        cause = "The player's loader marked the copy funeOS was written to unbootable (slot " + o.f_slot() + ", " +
                active + "): funeOS stopped before it marked that copy started, or that copy's loader did not load.";
    else
        cause = "The player's loader did not try the copy funeOS was written to (slot " + o.f_slot() + ": " +
                std::to_string(f.tries) + " tries left, " + active + ").";
    io_.log.line("went back: " + cause);
    std::string text = fill(kStopWentBack, {upper_first(rerun_word())});
    if (j_.has("again") || again_used())
        text = std::string(kStopWentBackAgain) + (f_active ? " The player is waiting in its bootloader." : "");
    else if (f_active)
        text = "funeOS did not start, and the player is waiting in its bootloader. " + upper_first(rerun_word()) + ".";
    if (s_active) {
        none_line("");
        fb.reboot();
        fb.close();
    }
    return stop("went_back", text);
}

Flow::Step Flow::slot_state(const std::string& why)
{
    return stop("slot_state", "The player's bootloader did not report which system is active (" + journal_shown(why) +
                                  "). The player stays in its bootloader.");
}

Flow::Step Flow::busy_unlock(Fastboot& fb, const Seen& s)
{
    fb.drain();
    bool ok = false;
    std::string v = fb_var(fb, "unlocked", ok);
    if (ok && v.empty()) {
        fb.drain();
        v = fb_var(fb, "unlocked", ok);
    }
    if (!ok) {
        if (io_.clock.unix_s() - journal_time(j_.get("unlock_start")) < kUnlockWaitS) {
            wait_line(kUnlocking);
            return again();
        }
        j_.add("unlock_done", "lost " + unix_text());
        return power_off();
    }
    Step w;
    if (!fb_ours(fb, s, w))
        return w;
    j_.add("unlock_done", (v == "yes" ? std::string() : std::string("no ")) + unix_text());
    none_line(kWipePrompt);
    return now();
}

Flow::Step Flow::unlock(Fastboot& fb, const Orientation& o)
{
    if (!o.valid()) {
        fb.reboot();
        fb.close();
        return again();
    }
    if (!j_.has("f_state") && !j_.has("again")) {
        FState f;
        bool kept = f_state_before_unlock(j_, f);
        if (!kept) {
            f = read_f_state(fb, o);
            if (!f.ok && fb.tainted())
                return fb_fault(fb);
            if (!f.ok) {
                std::string stay = loader_end(fb);
                return fail("The player's bootloader did not report which system is active before the unlock (" +
                            journal_shown(f.why) + ")." + stay);
            }
        }
        j_.add("f_state", f_state_text(f));
        reads_.push_back(std::string(kept ? "f_state kept " : "f_state ") + f_state_text(f));
        if (f_never_used(f, o) && !kept_record(j_))
            io_.log.line("never used: the copy funeOS goes to reads factory fresh (" + f_state_words(f, o) +
                         "; active slot " + journal_shown(f.current) + ")");
    }
    FbReply ar = fb.unlock_ability();
    int ability = fb_ability(ar);
    if (lost())
        return reconnect();
    if (fb.tainted())
        return fb_fault(fb);
    if (ability < 0) {
        std::string got = journal_shown(ar.info.empty() ? fb_reply_text(ar) : ar.info.back());
        std::string stay = loader_end(fb);
        return stop("unlock_check", "The player's bootloader did not answer its unlock check (" + got +
                                        "). Nothing on the player was changed." + stay);
    }
    if (ability == 0 && oem_trip_) {
        std::string stay = loader_end(fb);
        return stop("unlock_ability", "The player's bootloader does not allow the unlock although OEM unlocking is "
                                      "on. Nothing on the player was changed." + stay);
    }
    if (ability == 0) {
        oem_trip_ = true;
        oem_wait_ = true;
        note("The player's bootloader does not allow the unlock yet. The player is restarting into Android.");
        none_line("");
        fb.reboot();
        fb.close();
        return again();
    }
    wait_line(kUnlocking);
    if (!j_.add("unlock_start", unix_text()))
        return journal_failed();
    FbReply r = fb.oem_unlock();
    if (r.status == FbStatus::Fail) {
        j_.add("unlock_done", "refused " + unix_text());
        std::string stay = loader_end(fb);
        return stop("unlock", "The player refused to unlock its bootloader (" + journal_shown(r.text) +
                                  "). Android on the player may have been reset." + stay);
    }
    if (r.status == FbStatus::Timeout)
        return again();
    if (r.status == FbStatus::OutTimeout) {
        j_.add("unlock_done", "no " + unix_text());
        return fb_fault(fb);
    }
    if (r.status == FbStatus::Usb)
        return fb_fault(fb);
    if (!r.ok())
        return fail("The player's bootloader gave an unexpected answer to the unlock (" +
                    journal_shown(r.status == FbStatus::Data ? "DATA" + r.text : r.text) +
                    "). The bootloader may still be unlocking. Leave it on and connected, then " + rerun_word() + ".");
    bool ok = false;
    std::string v = fb_var(fb, "unlocked", ok);
    j_.add("unlock_done", (ok && v == "yes" ? std::string() : std::string("no ")) + unix_text());
    if (fb.tainted())
        return fb_fault(fb);
    none_line(std::string(kWipePrompt) + " " + kDarkScreen);
    return now();
}

bool Flow::allowed(const std::string& part) const
{
    Orientation o = recorded();
    if (kind_ == "install" || kind_ == "reinstall")
        return part == o.f_part("vbmeta") || part == o.f_part("dtbo") || part == o.f_part("boot") ||
               part == o.f_part("system") || part == "misc";
    if (kind_ == "r2")
        return part == "userdata" || part == "gpt" || part == kSonyLogo;
    if (kind_ == "r3")
        return part == o.f_part("vbmeta") || (!release_build() && !io_.dev_boot_stock.empty() && part == o.s_part("boot"));
    return false;
}

std::string Flow::sony_logo(const std::string& dir) const
{
    std::string list, data, serial;
    if (!read_file(path_join(dir, "parts.txt"), list))
        return "";
    std::string head = std::string("item ") + kSonyLogo + " " + kSonyLogo + " ", tail;
    for (const std::string& l : lines_of(list)) {
        if (l.rfind("serial ", 0) == 0)
            serial = trimmed(l.substr(7));
        if (l.rfind(head, 0) == 0)
            tail = trimmed(l);
    }
    if (serial != serial_ ||
        !read_file(path_join(path_join(dir, "parts"), std::string(kSonyLogo) + ".img"), data, kSonyPartBytes) ||
        data.size() != kSonyPartBytes)
        return "";
    Md5 m;
    m.update(data.data(), data.size());
    std::string want = " " + std::to_string(kSonyPartBytes) + " " + m.hex();
    if (tail.size() < want.size() || tail.compare(tail.size() - want.size(), want.size(), want) != 0)
        return "";
    auto read = [](void* arg, uint64_t off, uint64_t n, std::vector<uint8_t>& out) {
        const std::string& d = *(const std::string*)arg;
        out.assign(d.begin() + (long)off, d.begin() + (long)(off + n));
        return true;
    };
    Ext4 x{read, &data, data.size()};
    uint32_t ino = 0;
    std::vector<uint8_t> node;
    std::string gz;
    if (!ext_open(x, false) || !ext_find(x, 2, kSonyLogoFile, ino) || !ino || !ext_inode(x, ino, node) ||
        !ext_kind(x, node, 0x8000, "no file") || !ext_file(x, node, kSonyLogoMax, gz) || gz.size() < 18)
        return "";
    return memcmp(gz.data() + gz.size() - sizeof kSonyLogoEnd, kSonyLogoEnd, sizeof kSonyLogoEnd) == 0 ? data : "";
}

bool Flow::put_sony_logo(Fastboot& fb, std::string& left, Step& w)
{
    std::string data;
    if (!other_set_)
        for (const std::string& dir : {folder_, j_.folder()})
            if (data.empty() && !dir.empty())
                data = sony_logo(dir);
    bool refused = false;
    left = data.empty() ? kStartScreenKept : "";
    if (!data.empty() && !write(fb, kSonyLogo, data, w, &refused)) {
        if (!refused)
            return false;
        left = kStartScreenRefused;
    }
    io_.log.line(std::string("start screen: boot_logo ") +
                 (refused ? "refused" : data.empty() ? "not written, no backup of Sony's" : "written"));
    return true;
}

bool Flow::write(Fastboot& fb, const std::string& part, const std::string& data, Step& w, bool* refused_out)
{
    if (!allowed(part)) {
        w = fail("This step does not write " + part + ".");
        return false;
    }
    bool zero = std::all_of(data.begin(), data.end(), [](char c) { return c == 0; });
    if (part == "misc" && data != misc_sector()) {
        w = fail("Only the install record is written to misc.");
        return false;
    }
    if (part == "userdata" && (data.size() != kUserdataHead || !zero)) {
        w = fail("Only zeros are written to the start of userdata.");
        return false;
    }
    if (fb.tainted()) {
        w = fb_fault(fb, part);
        return false;
    }
    if (!j_.add("fb_write", "start " + part + " " + std::to_string(data.size()) + " " + unix_text())) {
        w = journal_failed();
        return false;
    }
    std::string refused = "The player's bootloader refused to write " + part + " (";
    FbReply r = fb.download((const uint8_t*)data.data(), data.size());
    if (!r.ok()) {
        j_.add("fb_write", "done " + part);
        w = out_of_step(r)               ? desync(fb, "download " + part + ": " + fb_reply_text(r), true)
            : r.status == FbStatus::Fail ? fail(refused + journal_shown(r.text) + ").")
                                         : fb_fault(fb, part);
        return false;
    }
    r = fb.command("flash:" + part, fb_flash_ms(data.size()));
    if (r.status == FbStatus::Timeout || r.status == FbStatus::Usb) {
        w = fb_fault(fb, part);
        return false;
    }
    j_.add("fb_write", "done " + part);
    if (r.ok())
        return true;
    if (refused_out && r.status == FbStatus::Fail && !out_of_step(r)) {
        *refused_out = true;
        return false;
    }
    w = out_of_step(r)               ? desync(fb, "flash:" + part + ": " + fb_reply_text(r), true)
        : r.status == FbStatus::Fail ? fail(refused + journal_shown(r.text) + ").")
                                     : fb_fault(fb, part);
    return false;
}

Flow::Step Flow::flash_f(Fastboot& fb, const Orientation& o)
{
    const A105Release& rel = *rel_;
    const UptEntry* dt = rel.dtbo_for(model());
    const UptEntry* vb = rel.entry("vbmeta");
    const UptEntry* bo = rel.entry("boot");
    const UptEntry* sy = rel.entry("system");
    if (!dt || !vb || !bo || !sy || misc_sector().empty())
        return fail("a105.upt holds nothing for " + model() + ".");
    bool ok = false;
    std::string cur = fb_var(fb, "current-slot", ok);
    reads_.push_back("current-slot " + cur);
    for (int i = 0; i < 2; i++) {
        SlotVars v = slot_vars(fb, i);
        reads_.push_back("slot " + slot_letter(i) + " successful " + v.successful + " tries " + std::to_string(v.tries) +
                         " unbootable " + v.unbootable);
    }
    std::string why = stock_fallback(slot_vars(fb, o.s()), stock_seen(o), j_.has("stock_verified"));
    if (fb.tainted())
        return fb_fault(fb);
    if (!why.empty()) {
        std::string cause = "Android cannot be the system to go back to (" + why + ").";
        if (kind_ != "install")
            return stop("fallback", cause);
        io_.log.line(cause);
        std::string stay = loader_end(fb);
        std::string then = "Android is starting. Once it has started, ";
        if (j_.has("unlock_start"))
            then = "Android was reset. " + std::string(kWipePrompt) + " Finish its setup screens, then ";
        return stop("fallback", "funeOS was not written. Android on this player is not ready to be the system to go "
                                "back to. " + then + rerun_word() + "." + stay);
    }
    uint64_t vbs = 0, dts = 0, bos = 0, sys = 0, mis = 0, kept = 0;
    if (!part_bytes(fb, o.f_part("vbmeta"), vbs) || !part_bytes(fb, o.f_part("dtbo"), dts) ||
        !part_bytes(fb, o.f_part("boot"), bos) || !part_bytes(fb, o.f_part("system"), sys) ||
        !part_bytes(fb, "misc", mis))
        return fb.tainted() ? fb_fault(fb) : fail("The player's bootloader did not report the partition sizes.");
    if (vb->size > vbs || dt->size > dts || bo->size > bos || sy->size > sys || mis < kMiscSector)
        return fail("a105.upt does not fit the player's partitions.");
    bool data_kept = part_bytes(fb, "funeos", kept);
    if (fb.tainted())
        return fb_fault(fb);
    std::string vbd, dtd, bod, syd;
    if (!entry_bytes(rel, *vb, vbd) || !entry_bytes(rel, *dt, dtd) || !entry_bytes(rel, *bo, bod) ||
        !entry_bytes(rel, *sy, syd))
        return fail("a105.upt changed since it was checked.");
    if (!j_.add("flash_F", "start " + rel.sha_hex))
        return journal_failed();
    auto said = [&](int n) { wait_line(fill(kM500Writing, {std::to_string(n), "5"})); };
    std::string zero(std::min<uint64_t>(kVbmetaZero, vbs), '\0');
    const std::pair<std::string, const std::string*> seq[] = {
        {o.f_part("vbmeta"), &zero}, {o.f_part("dtbo"), &dtd}, {o.f_part("boot"), &bod}, {o.f_part("system"), &syd}};
    Step st;
    int step = 0;
    for (const auto& w : seq) {
        said(++step);
        if (!write(fb, w.first, *w.second, st))
            return st;
    }
    said(++step);
    if (!rearm(fb, o, st) || !write(fb, o.f_part("vbmeta"), vbd, st))
        return st;
    if (!f_vars(fb, o))
        return fb.tainted() ? fb_fault(fb) : fail("funeOS is not the active system after the last write.");
    if (data_kept)
        j_.add("funeos_kept");
    none_line(kAfterWrites);
    fb.reboot();
    fb.close();
    j_.add("flash_F", "done " + rel.sha_hex);
    j_.copy();
    return again();
}

bool Flow::rearm(Fastboot& fb, const Orientation& o, Step& w)
{
    FbReply r = fb.set_active(o.f_slot());
    if (r.status == FbStatus::Bad && r.text == "avb IO error")
        w = fail("The player's bootloader could not make funeOS active (set_active, avb IO error).");
    else if (r.status == FbStatus::Bad || r.status == FbStatus::Data)
        w = desync(fb, "set_active:" + o.f_slot() + ": " + fb_reply_text(r), false);
    else if (r.status == FbStatus::Fail)
        w = fail("The player's bootloader refused to make funeOS active (" + journal_shown(r.text) + ").");
    else if (!r.ok())
        w = fb_fault(fb);
    if (!r.ok())
        return false;
    if (!f_vars(fb, o)) {
        w = fb.tainted() ? fb_fault(fb)
                         : fail("funeOS is not active after the switch (" + o.f_slot() + ").");
        return false;
    }
    if (!write(fb, "misc", misc_sector(), w))
        return false;
    FState f;
    if (f_vars(fb, o, &f))
        return true;
    w = fb.tainted() ? fb_fault(fb)
                     : fail("funeOS is not active after the install record was written (the bootloader reads " +
                            journal_shown(f.current) + "; " + f_state_words(f, o) + "). " +
                            upper_first(rerun_word()) + ".");
    return false;
}

bool Flow::f_vars(Fastboot& fb, const Orientation& o, FState* got)
{
    FState f = read_f_state(fb, o);
    if (got)
        *got = f;
    return f.ok && f.tries == kFactoryTries && f.successful == "no" && f.unbootable == "no" &&
           slot_index(f.current) == o.f();
}

std::string Flow::misc_sector() const
{
    uint64_t floor = 0;
    if (kind_ == "reinstall" && !fb_number(j_.get("floor"), floor))
        return "";
    return install_sector(*rel_, model(), recorded().f(), std::min<uint64_t>(floor, rel_->seq));
}

bool Flow::parts_present(Fastboot& fb, bool unlocked, Step& w)
{
    if (j_.has("parts_present"))
        return true;
    const StockModel* m = rows();
    if (model().empty()) {
        std::string stay = loader_end(fb);
        w = stop("rows", "This computer has no record of the player's model. Start the player into funeOS and " +
                             rerun_word() + "." + stay);
        return false;
    }
    if (!m || m->parts.empty()) {
        std::string stay = loader_end(fb);
        w = stop("rows", "There is no data for this NW-A105 model." + stay);
        return false;
    }
    std::vector<std::string> missing;
    size_t answered = 0;
    for (const StockPart& p : m->parts) {
        uint64_t bytes = 0;
        if (part_bytes(fb, p.name, bytes))
            answered++;
        else if (fb.tainted())
            break;
        else
            missing.push_back(p.name);
    }
    if (fb.tainted()) {
        w = fb_fault(fb);
        return false;
    }
    if (missing.empty()) {
        j_.add("parts_present");
        return true;
    }
    if (!answered && !unlocked)
        return true;
    std::string stay = loader_end(fb);
    w = stop("stock_layout", "The player's bootloader did not report the size of " + names_list(missing) +
                                 ". Only Sony's original layout is supported." + stay);
    return false;
}

bool Flow::model_check(Adb& a, Step& w, bool rec)
{
    if (model_checked_)
        return true;
    ModelRead m = model_read(a, rec);
    if (!m.answered) {
        w = fail("funeOS on the player did not report the model.");
        return false;
    }
    bool restore = kind_ == "r1" || kind_ == "r2" || kind_ == "r3";
    if (!m.ready) {
        w = bounded_wait("mode", kModeWaitMs, "funeOS is starting.",
                         std::string("funeOS on the player did not finish starting in 3 minutes.") +
                             (restore ? " Start it into its recovery menu and " + rerun_word() + "." : ""));
        return false;
    }
    wait_done("mode");
    if (m.model.empty()) {
        w = fail("The player's model did not read (" + m.cause + "). Restart the player and " + rerun_word() +
                 "; if it repeats, funeOS cannot read the Android files it needs.");
        return false;
    }
    if (!model().empty() && model() != m.model) {
        io_.log.line("model_changed: the player reports " + m.model + ", the record has " + model());
        if (!j_.add("model", m.model)) {
            w = journal_failed();
            return false;
        }
        note(kModelNote);
    }
    if (j_.get("model").empty())
        j_.add("model", m.model);
    model_checked_ = true;
    return true;
}

bool Flow::space_gate(uint64_t need, bool& read, std::string& why)
{
    uint64_t have = 0;
    read = io_.free ? io_.free(folder_, have, &why) : free_space(folder_, have, &why);
    if (!read)
        return false;
    if (have >= need)
        return true;
    if (flow_board() != Board::A30)
        show(Gate::Space, {gb(need), folder_, gb(have), io_.ui.other_folder(false)});
    else if (bound_)
        why = fill(kA30Space, {gb(need), folder_, gb(have), io_.ui.other_folder(true)});
    else if (!lost())
        present(Gate::Space, fill(kA30SpaceFirst, {gb(need), folder_, gb(have), io_.ui.other_folder(false)}));
    return false;
}

bool Flow::battery_ok(int pct, const std::string& read, Step& w)
{
    if (pct < 0) {
        w = fail("The player's battery level did not read (" + read + "). " + upper_first(rerun_word()) +
                 " once the player has started fully.");
        return false;
    }
    if (pct < kBatteryMin) {
        show(Gate::Battery, {std::to_string(kBatteryMin), std::to_string(pct)});
        w = again(kBatteryMs);
        return false;
    }
    return true;
}

UnitLock Flow::lock_take(Adb& a, std::string& why)
{
    std::string boot = sh_text(a, "cat /proc/sys/kernel/random/boot_id"), holder;
    std::string owner = unit_lock_owner(run_id_, boot.empty() ? "unknown" : boot);
    UnitLock l = unit_lock_take(a, owner, holder, &why);
    if (l == UnitLock::Ours) {
        lock_owner_ = owner;
        lock_boot_ = boot;
    } else if (l == UnitLock::Other) {
        why = "held by " + holder;
    }
    return l;
}

bool Flow::unit_lock(Adb& a, Step& w)
{
    std::string why;
    UnitLock l = lock_take(a, why);
    if (l == UnitLock::Ours) {
        drop(Gate::DevLock);
        return true;
    }
    if (l == UnitLock::Error) {
        w = fail("The player could not be reserved (" + why + ").");
        return false;
    }
    show(Gate::DevLock);
    w = again(kSlowMs);
    return false;
}

void Flow::unit_unlock(Adb& a)
{
    if (!lock_owner_.empty())
        unit_lock_release(a, lock_owner_);
    lock_owner_.clear();
}

void Flow::end_cleanup()
{
    if (flow_board() == Board::DX160) {
        dx_leave();
        return;
    }
    if (kind_ != "r3" || !j_.has("end_written") || j_.has("locked"))
        return;
    Seen s = look();
    if (s.kind != UnitKind::Funeos)
        return;
    Adb a(usb_, io_.clock, io_.log);
    std::string cmdline, why;
    if (a.open(s.dev) != UsbError::Ok || a.connect(nullptr, kConnectMs) != AdbState::Connected)
        why = "adb did not connect (" + a.error() + ")";
    else if (!sh_cat(a, "/proc/cmdline", cmdline) ||
             lowered(cmdline_value(cmdline, "androidboot.serialno")) != lowered(serial_))
        why = "the player on USB is not this run's";
    else if (lock_take(a, why) != UnitLock::Ours)
        why = "the unit lock did not take (" + why + ")";
    if (!why.empty()) {
        io_.log.line("end cleanup: " + why + "; " + run_file("funeos.restore.end") + " stays");
        return;
    }
    sh_ok(a, "rm -f " + run_file("funeos.restore.end"));
    unit_unlock(a);
}

Flow::Step Flow::to_fastboot(Adb& a)
{
    Step w;
    if (!unit_lock(a, w))
        return w;
    const std::string shown = run_file("funeos.show"), writing = run_file("funeos.writing");
    const std::string install = run_file(instwords::kInstallFile), shown_err = run_file("funeos.showerr");
    const std::string bad_record = rewritten_pattern() + " " + shown_err;
    std::string out, cmd = "rm -f " + shown + " " + shown_err + "; echo step writing && test ! -e " + writing +
                           " && echo step install && ! grep -E '^(" + instwords::kWriting + "|" +
                           instwords::kFinishing + ")' " + install +
                           " && echo step show && { funeos-abrefill show > " + shown + " 2> " + shown_err +
                           "; r=$?; cat " + shown_err + "; test $r -eq 0 || grep -qE " + bad_record + "; }" +
                           " && echo step slots && { grep -q '^" + instwords::kSlot + "' " + shown +
                           " || grep -qE " + bad_record + "; }" +
                           " && echo step record && ! grep -E " + busy_pattern() + " " + shown +
                           " && echo step bootloader && funeos-abrefill bootloader 2>&1 && reboot";
    std::string text;
    int rc = -1;
    bool ran = a.exec(adb_wrap(cmd), into(text, kAdbTextMax), kAdbMsgMs, "", kAdbTextMs),
         read = ran && adb_unwrap(text, out, rc);
    std::string step, after;
    for (const std::string& l : lines_of(read ? out : text)) {
        std::string t = trimmed(l);
        if (t.rfind("step ", 0) == 0) {
            step = t.substr(5);
            after.clear();
        } else {
            after += t + "\n";
        }
    }
    if (read ? rc == 0 : step == "bootloader") {
        loader_boot_ = lock_boot_;
        loader_at_ = io_.clock.now_ms() + 1;
        lock_owner_.clear();
        a.close();
        io_.log.line(read ? std::string("to_fastboot sent (rc 0)") : "to_fastboot sent (step bootloader, the run cut)");
        const std::string said_line = tool_line(read ? out : text);
        if (record_rewritten(said_line))
            io_.log.line("to_fastboot: the boot record did not read (" + said_line + ")");
        none_line(kToLoader);
        return again();
    }
    if (!read) {
        std::string cause = ran ? std::string("no rc line") : a.error();
        unit_unlock(a);
        io_.log.line("to_fastboot did not read (" + cause + ")");
        return fail("The player did not answer the switch to its bootloader (" + cause +
                    (step.empty() ? "" : ", last step " + step) + ").");
    }
    std::string head = first_line(after), said = head.empty() ? "" : " (" + head + ")";
    std::string why = step == "writing"      ? std::string("funeos.writing exists")
                      : step == "install"    ? "funeos.install reads " + head
                      : step == "show"       ? "funeos-abrefill show did not read (" + show_reason(after) + ")"
                      : step == "slots"      ? std::string("funeos-abrefill show did not read (no slot line)")
                      : step == "record"     ? head
                      : step == "bootloader" ? "funeos-abrefill bootloader or reboot failed" + said
                                             : "the guard printed no step";
    unit_unlock(a);
    io_.log.line("to_fastboot not sent (rc " + std::to_string(rc) + "): " + why);
    if (step != "writing" && step != "install" && step != "record")
        return fail("The player did not switch to its bootloader (" + why + ").");
    wait_line(kInstalling);
    return again(kSlowMs);
}

bool Flow::crash_net(Adb& a, Step& w)
{
    auto starting = [&] {
        wait_line("funeOS is starting.");
        w = again(kSlowMs);
        return false;
    };
    auto dead = [&](const std::string& why, const std::string& text) {
        io_.log.line("crash net: " + why);
        if (!j_.add("crash_net", why)) {
            w = journal_failed();
            return false;
        }
        note(text + " Installing funeOS again.");
        w = now();
        return false;
    };
    const std::string marks = "pcryh";
    std::string cmd = "cat /proc/sys/kernel/random/boot_id; echo p; pidof funeos; echo c; cat /data/funeos/crashnet; "
                      "echo r; cat /data/funeos/runs; echo y; test -e " + run_file("funeos.healthy") +
                      " && echo healthy; echo h; cat " + run_file("funeos.hb");
    std::string out, got[6];
    int rc = -1;
    size_t k = 0;
    if (sh(a, cmd, out, rc))
        for (const std::string& l : lines_of(out)) {
            std::string t = trimmed(l);
            if (k < marks.size() && t == marks.substr(k, 1))
                k++;
            else if (got[k].empty())
                got[k] = t;
        }
    uint64_t t = io_.clock.now_ms();
    if (k < marks.size() || got[0].empty()) {
        if (lost()) {
            w = reconnect();
            return false;
        }
        if (!read_at_ || t - polled_at_ >= kStartMs)
            read_at_ = t;
        polled_at_ = t;
        if (t - read_at_ >= kStartMs)
            return dead("no full read for " + std::to_string(kStartMs / 1000) + " s", kStopCrashNet);
        return starting();
    }
    const std::string &boot = got[0], &pid = got[1], &net = got[2], &runs = got[3], &hb = got[5];
    bool healthy = got[4] == "healthy";
    if (boot != boot_) {
        if (++boots_ > kBootsMax)
            return dead(std::to_string(kBootsMax) + " boots without healthy",
                        "The player restarted " + std::to_string(kBootsMax) + " times without funeOS starting fully.");
        boot_ = boot;
        net_ = net;
        pid_.clear();
        hb_.clear();
        hb_moved_ = false;
        beat_at_ = 0;
        alive_at_ = hb_at_ = t;
    } else if (t - polled_at_ >= kStartMs) {
        alive_at_ = hb_at_ = t;
    }
    polled_at_ = read_at_ = t;
    if (healthy)
        boots_ = 0;
    if (!pid.empty() && pid != pid_) {
        pid_ = pid;
        hb_at_ = t;
        beat_at_ = 0;
    }
    if (!pid.empty() && !hb.empty() && hb != hb_) {
        hb_moved_ = hb_moved_ || !hb_.empty();
        hb_ = hb;
        hb_at_ = alive_at_ = t;
        if (!beat_at_)
            beat_at_ = t;
    }
    if (!healthy && beat_at_ && t - beat_at_ >= kHealthyMs)
        return dead("no healthy " + std::to_string(kHealthyMs / 1000) + " s after the first heartbeat",
                    "funeOS on the player did not finish starting in 15 minutes.");
    if (pid.empty() || hb.empty()) {
        if (pid.empty() && !net.empty() && net != net_ && head_word(net) == head_word(runs.substr(runs.find(' ') + 1)))
            return dead("the player's crash net acted (" + net + ")", kStopCrashNet);
        if (t - alive_at_ >= kStartMs)
            return dead("no player for " + std::to_string(kStartMs / 1000) + " s", kStopCrashNet);
        return starting();
    }
    if (t - hb_at_ >= kStartMs)
        return dead("heartbeat still for " + std::to_string(kStartMs / 1000) + " s", kStopCrashNet);
    if (t - hb_at_ >= kHbStillMs)
        return starting();
    return true;
}

Flow::Step Flow::funeos_step(const Seen& s)
{
    Adb a(usb_, io_.clock, io_.log);
    Step w;
    if (!adb_up(s, a, w, false))
        return w;
    if (!end_cleared_) {
        if (!unit_lock(a, w))
            return w;
        sh_ok(a, "rm -f " + run_file("funeos.restore.end"));
        unit_unlock(a);
        end_cleared_ = true;
    }
    std::string cmdline;
    sh_cat(a, "/proc/cmdline", cmdline);
    bool rec = !cmdline_has(cmdline, "skip_initramfs");
    if (!rec && cmdline_value(cmdline, "androidboot.mode") == "charger") {
        if (sh_ok(a, "test -e " + run_file("funeos.chargewait")))
            wait_line(kCharging);
        else
            show(Gate::Charger);
        return again();
    }
    Orientation f = Orientation::funeos_on(cmdline_value(cmdline, "androidboot.slot_suffix"));
    Orientation o = recorded();
    if (rec) {
        std::string conf;
        sh_cat(a, "/etc/funeos/ab.conf", conf);
        if (conf.find("own=stock") != std::string::npos)
            f = Orientation::stock_on(cmdline_value(cmdline, "androidboot.slot_suffix"));
        if (!o.valid() && f.valid())
            j_.add("orientation", f.text());
        return rec_dispatch(a, f);
    }
    if (!f.valid())
        return fail("funeOS reports no active system.");
    if (!o.valid()) {
        j_.add("orientation", f.text());
        o = f;
    } else if (f != o) {
        return fail("funeOS runs from the partitions this computer recorded as Android's.");
    }
    Step mw;
    if (!model_check(a, mw))
        return mw;
    if (kind_ == "reinstall" && !flash_done() && !j_.has("handed"))
        return reinstall(a, o, false);
    std::string mode = first_line(sh_text(a, "cat " + run_file("funeos.mode")));
    if (mode != "setup" && mode != "normal")
        return mode_hold(a, mode);
    mode_seen(mode);
    if (mode == "normal" && !flash_done() && !j_.has("handed") && !j_.has("to_fastboot")) {
        if (!j_.add("stop", kFuneosRuns))
            return journal_failed();
        io_.log.line("funeOS already runs on the player: its version decides");
        kind_.clear();
        model_checked_ = false;
        rel_ = io_.a105 && io_.a105->has_latest ? &io_.a105->latest : nullptr;
        return pin(mw) ? now() : mw;
    }
    if (!flash_done() && !j_.has("handed")) {
        if (!j_.add("to_fastboot"))
            return journal_failed();
        return to_fastboot(a);
    }
    return past_handoff(a, o, mode);
}

Flow::Step Flow::past_handoff(Adb& a, const Orientation& o, const std::string& mode)
{
    hand(o);
    if (mode == "setup")
        return setup_told(a);
    std::string sc;
    sh_cat(a, run_file("funeos.stockcopy"), sc);
    std::string refused = copy_refused(sc);
    if (!refused.empty() && !refused_form(refused))
        return told(Outcome::Stopped, "stockcopy",
                    "funeOS could not copy the parts it needs from Android (" + refused + ").",
                    "funeOS is on the player.");
    Step w;
    std::string off;
    if (!gl_up(a, w, off))
        return w;
    std::string state = "funeOS runs on the player.";
    if (!refused.empty()) {
        io_.log.line("stockcopy: " + refused);
        state += std::string(" ") + kStockCopyNote;
    }
    if (!off.empty()) {
        io_.log.line("gl: " + off);
        state += std::string(" ") + kGlNote;
    }
    return told(Outcome::Done, "handed", "", state);
}

bool Flow::gl_up(Adb& a, Step& w, std::string& off)
{
    std::string out, got[2];
    std::string cmd = "echo p; pidof funeos-gl; echo f; grep -m 1 -E 'funeos: gl (init failed|off)' " +
                      run_file("funeos.log");
    int rc = -1;
    size_t k = 0;
    if (sh(a, cmd, out, rc))
        for (const std::string& l : lines_of(out)) {
            std::string t = trimmed(l);
            if (k < 2 && t == (k ? "f" : "p"))
                k++;
            else if (k && got[k - 1].empty())
                got[k - 1] = t;
        }
    uint64_t t = io_.clock.now_ms();
    if (!gl_at_)
        gl_at_ = t;
    if (k < 2 && lost()) {
        w = reconnect();
        return false;
    }
    if (!got[1].empty()) {
        off = "funeOS on the player runs without its GPU helper (" + got[1] + ").";
        return true;
    }
    if (k == 2 && !got[0].empty() && got[0] == gl_pid_ && t - gl_seen_ >= kGlUpMs)
        return true;
    if (k == 2 && !got[0].empty() && got[0] != gl_pid_) {
        gl_pid_ = got[0];
        gl_seen_ = t;
    }
    if (t - gl_at_ >= kStartMs) {
        off = "funeOS on the player did not start its GPU helper in " + std::to_string(kStartMs / 1000) + " s.";
        return true;
    }
    wait_line("funeOS is starting.");
    w = again(gl_pid_.empty() ? kSlowMs : kGlUpMs);
    return false;
}

void Flow::hand(const Orientation& o)
{
    if (j_.has("handed"))
        return;
    if (j_.has("recovery_seen") && !j_.has("parts"))
        j_.add("parts", "skipped_on_unit");
    std::string t = unix_text();
    j_.add("kept", "handed " + o.text() + " " + t);
    j_.add("handed", t);
    j_.copy();
}

std::string Flow::misc_words(const RecView& v) const
{
    if (!v.adb.empty())
        return "funeOS on the player did not report its boot record (" + v.adb + ").";
    return "funeOS on the player could not read its boot record (" + show_reason(v.text) + "). " +
           upper_first(rerun_word()) + "; if it repeats, the player's boot record is damaged.";
}

Flow::RecView Flow::rec_view(Adb& a)
{
    RecView v;
    int rc = -1;
    if (!sh(a, "funeos-abrefill show 2>&1", v.text, rc))
        v.adb = a.error();
    v.why = tool_line(v.text);
    for (const std::string& l : lines_of(v.text)) {
        std::string t = trimmed(l);
        if (t == trimmed(instwords::kBcb) || t.rfind(instwords::kBcb, 0) == 0) {
            v.read = true;
            v.bcb = trimmed(t.substr(trimmed(instwords::kBcb).size()));
        }
        if (t.rfind(instwords::kResult, 0) == 0)
            v.result = t.substr(strlen(instwords::kResult));
        if (v.result == instwords::kNone)
            v.result.clear();
        if (t.rfind(instwords::kRecordV1, 0) != 0)
            continue;
        std::istringstream in(t);
        std::vector<std::string> w;
        for (std::string x; in >> x;)
            w.push_back(x);
        if (w.size() < 4)
            continue;
        v.record = true;
        v.kind = w[2];
        v.state = w[3];
        for (size_t i = 4; i + 1 < w.size(); i++) {
            if (w[i] == instwords::kTarget)
                v.target = w[i + 1];
            if (w[i] == instwords::kSha)
                v.sha = w[i + 1];
        }
    }
    if (v.read && !v.why.empty())
        io_.log.line("show: " + v.why);
    v.install = first_line(sh_text(a, "cat " + run_file(instwords::kInstallFile)));
    v.writing = sh_ok(a, "test -e " + run_file("funeos.writing"));
    v.kept = sh_ok(a, "test -e " + run_file("funeos.kept"));
    v.seq_ok = fb_number(sh_text(a, "cat /etc/funeos/seq"), v.seq);
    return v;
}

bool Flow::rec_busy(const RecView& v) const
{
    bool other = v.record && (v.kind == instwords::kUpdate || v.kind == instwords::kReflash ||
                              v.state == instwords::kWriting);
    return other || v.writing || v.install.rfind(instwords::kWriting, 0) == 0 ||
           v.install == instwords::kFinishing;
}

bool Flow::rec_mine(const RecView& v, const Orientation& f) const
{
    return v.record && v.kind == instwords::kInstall && v.state == instwords::kArmed && f.valid() &&
           slot_index(v.target) == f.f() && v.sha == rel_->sha_hex;
}

bool Flow::live_split(Adb& a, bool& split, std::string& why)
{
    std::string gpt;
    GptTable t;
    if (!dump_to(a, dump_disk_cmd(0, kGptPrimarySectors * kSector), kGptPrimarySectors * kSector, gpt)) {
        why = a.error();
        return false;
    }
    why = gpt_parse(gpt, t);
    if (!why.empty())
        return false;
    split = t.find("funeos") != nullptr;
    return true;
}

Flow::Step Flow::rec_dispatch(Adb& a, const Orientation& f)
{
    RecView v = rec_view(a);
    if (!v.read)
        return fail(misc_words(v));
    if (v.record && v.kind == instwords::kInstall && v.install.empty()) {
        wait_line("funeOS is starting.");
        return again();
    }
    if (v.install.rfind(instwords::kExit, 0) == 0) {
        none_line(kAfterWrites);
        wait_line(kAfterWrites);
        return again();
    }
    if (v.kept) {
        show(Gate::ToFastboot);
        return again();
    }
    if (rec_busy(v)) {
        if (j_.has("recovery_seen")) {
            hand(f);
            none_line(kAfterWrites);
        }
        wait_line(kInstalling);
        return again();
    }
    if (j_.has("handed")) {
        if (v.record)
            return done("handed", hand_page());
        show(Gate::RecMenu);
        return again();
    }
    bool mine = rec_mine(v, f);
    if (!flash_done()) {
        if (mine && v.seq_ok && v.seq == rel_->seq && j_.get("flash_F") != "redo") {
            j_.add("flash_F", "done " + rel_->sha_hex);
            return now();
        }
        if (!j_.has("to_fastboot")) {
            if (kind_ == "reinstall")
                return reinstall(a, f, true);
            show(Gate::RecMenu);
            return again();
        }
        std::string older = !mine && v.seq_ok ? older_stop(*rel_, v.seq) : "";
        if (!older.empty())
            return stop("older", older);
        return to_fastboot(a);
    }
    if (mine)
        return recovery_step(a, f, v);
    bool split = false;
    std::string why;
    if (!v.record && !live_split(a, split, why))
        return io_.ui.cancelled() ? cancelled() : fail("The player's partition table did not read (" + why + ").");
    if (!v.record && split) {
        hand(f);
        none_line(kAfterWrites);
        show(Gate::RecMenu);
        return again();
    }
    if (!v.record) {
        io_.log.line("install record gone, recovery result " + (v.result.empty() ? "none" : journal_shown(v.result)));
        return begin_again("record_gone", "The recovery menu dropped this install");
    }
    io_.log.line("another install record: " + journal_shown(v.kind) + " " + journal_shown(v.state) + " for slot " +
                 journal_shown(v.target) + ", release " + journal_shown(v.sha.substr(0, 8)));
    return begin_again("record_other", "The player has another install waiting");
}

Flow::Step Flow::recovery_step(Adb& a, const Orientation& f, const RecView& v)
{
    if (!j_.has("recovery_seen")) {
        Orientation o = recorded();
        if (o.valid() && o != f)
            return fail("funeOS runs from the partitions this computer recorded as Android's.");
        if ((!v.seq_ok || v.seq != rel_->seq) && !j_.has("recovery_seq")) {
            std::string seq = "seq " + std::to_string(v.seq) + ", this release " + std::to_string(rel_->seq);
            io_.log.line("recovery is another version (" + seq + ")");
            if (!j_.add("recovery_seq", seq))
                return journal_failed();
            note("The funeOS recovery on the player is another version, so the install may not finish.");
        }
    }
    if (v.bcb == kBcbBootloader) {
        none_line(kToLoader);
        return bounded_wait("leave", kGoneMs, kToLoader,
                            "The player did not restart into its bootloader within 15 s of its recovery menu choice.");
    }
    if (v.bcb != kBcbRecovery) {
        if (!v.bcb.empty() && j_.get("bcb") != journal_shown(v.bcb)) {
            io_.log.line("recovery bcb '" + journal_shown(v.bcb) + "', not " + kBcbRecovery);
            if (!j_.add("bcb", journal_shown(v.bcb)))
                return journal_failed();
            note("The funeOS recovery is in an unknown state, so the install may not start.");
        }
        return bounded_wait("pick", kStartMs, "funeOS is starting.",
                            "The funeOS recovery did not start the install in 40 s.");
    }
    wait_done("pick");
    if (!j_.has("recovery_seen") && !j_.add("recovery_seen", unix_text()))
        return journal_failed();
    none_line(kUnplugged);
    Step w;
    if (!unit_lock(a, w))
        return w;
    w = recovery_run(a, f);
    unit_unlock(a);
    return w;
}

Flow::Step Flow::recovery_run(Adb& a, const Orientation& o)
{
    const StockModel* m = rows();
    if (!m || m->relock.empty())
        return stop("rows", "There is no data for this NW-A105 model.");
    if (!j_.has("gpt_saved")) {
        wait_line("Backing up the player's partition table.");
        std::string why, from = save_gpt(a, why);
        if (from.empty())
            return io_.ui.cancelled()
                       ? cancelled()
                       : fail("The player's original partition table did not copy to this computer (" + why + ").");
        if (!j_.add("gpt_saved", from))
            return journal_failed();
    }
    if (j_.get("readback") != "ok") {
        wait_line("Checking what was written.");
        Readback b = readback(a, o);
        if (io_.ui.cancelled())
            return cancelled();
        if (b.upt)
            return fail("a105.upt changed since it was checked.");
        if (!b.unread.empty())
            return fail("Reading back " + b.part + " failed (" + b.unread + ").");
        if (!b.part.empty()) {
            if (!j_.add("readback", "differ " + b.part + " " + b.got + " " + b.want))
                return journal_failed();
            if (rec_busy(rec_view(a))) {
                hand(o);
                none_line(kAfterWrites);
                wait_line(kInstalling);
                return again();
            }
            io_.log.line("readback: " + b.part + " reads " + b.got + ", the release holds " + b.want);
            return stop("readback", "funeOS on the player does not match what was written. Choose BOOT ANDROID on "
                                    "the player, then " + rerun_word() + ".");
        }
        if (!j_.add("readback", "ok"))
            return journal_failed();
    }
    if (!j_.has("stock_checked")) {
        wait_line("Checking Android on the player.");
        StockCheck c = check_stock_slot(a, *m, o, false, [&] { return io_.ui.cancelled(); });
        for (const std::string& l : c.reads)
            io_.log.line("stock read " + l);
        if (io_.ui.cancelled())
            return cancelled();
        if (!c.read_ok) {
            io_.log.line("stock read failed " + c.why);
            return fail(fill(kAndroidUnread, {io_.ui.retry(want_ == "install")}));
        }
        if (c.source_ok) {
            if (!j_.add("stock_verified"))
                return journal_failed();
        } else {
            io_.log.line("stock parts: vendor or m4_os of " + model() + " is not its stock row's");
            if (!sony_noted_)
                note(kStockPartsNote);
        }
        if (!c.unread.empty()) {
            if (!j_.add("relock_rows", "unread " + c.unread))
                return journal_failed();
        } else if (!c.mismatch.empty()) {
            if (!j_.add("relock_rows", "differ " + c.mismatch))
                return journal_failed();
            note(kNoLockedRestore);
        }
        if (!j_.add("stock_checked"))
            return journal_failed();
    }
    if (!j_.has("bootloader_F")) {
        const std::string keys[2] = {"bootloader_F", "bootloader_S"};
        std::string lines[2] = {loader_line(a, *m, o.f_part("bootloader")), loader_line(a, *m, o.s_part("bootloader"))};
        if (lost())
            return reconnect();
        if (io_.ui.cancelled())
            return cancelled();
        for (int i = 0; i < 2; i++) {
            std::string line = lines[i].empty() ? "unread" : lines[i];
            reads_.push_back(keys[i] + " " + line);
            if (line.find("-ga243e37") == std::string::npos)
                reads_.push_back("note: " + keys[i] + " is not a u-boot build of commit a243e37");
            if (!j_.add(keys[i], line))
                return journal_failed();
        }
    }
    if (!j_.has("parts")) {
        std::string ch = j_.get("choices").empty() ? j_.kept("choices") : j_.get("choices");
        bool internal = false;
        PartSet set = PartSet::Small;
        if (ch.empty()) {
            if (!j_.add("choices", "off small"))
                return journal_failed();
            note(kNoChoice);
        } else if (!choices_parse(ch, internal, set)) {
            return fail(choices_damaged(ch, j_), "journal");
        }
        if (set == PartSet::None) {
            if (!j_.add("parts", "skip"))
                return journal_failed();
        } else if (file_exists(path_join(folder_, "parts.txt"))) {
            if (!j_.add("parts", "kept"))
                return journal_failed();
        } else {
            Step w;
            if (!a105_unit(w))
                return w;
            w = parts_run(a, o, set);
            if (w.kind != 1)
                return w;
        }
    }
    std::string want = j_.get("parts").rfind("skip", 0) == 0 ? "skip" : "done";
    std::string out;
    int rc = -1;
    if (!sh(a, "cat " + run_file(instwords::kInstallFile), out, rc))
        return fail("funeOS on the player did not report the install (" + a.error() + ").");
    std::string line = rc == 0 ? first_line(out) : "";
    if (line.rfind(instwords::kExit, 0) == 0) {
        none_line(kAfterWrites);
        wait_line(kAfterWrites);
        return again();
    }
    if (line.empty())
        return bounded_wait("install", kStartMs, "funeOS is starting.",
                            "The funeOS recovery did not report the install in 40 s.");
    wait_done("install");
    if (line == instwords::kHold) {
        std::string b = run_file("funeos.backup"), why;
        if (!put_text(a, b, {want}, &why))
            return fail("The backup choice did not reach the player (" + b + ": " + why + ").");
        return bounded_wait("hold", kStartMs, kCardCheck,
                            "The player's recovery did not take the backup choice in 40 s.");
    }
    wait_done("hold");
    if (line != "card checking")
        wait_done("card");
    if (line == "card checking")
        return bounded_wait("card", kBootWaitMs, kCardCheck,
                            "The player is still checking its microSD card after 10 minutes.");
    if (line.rfind("card ", 0) == 0 && line != "card ok") {
        io_.log.line("the player's card: " + line.substr(5));
        present(Gate::CardFile, !j_.has("card") && line == "card no card" ? kPutCard : kCardBack);
        return again(kSlowMs);
    }
    drop(Gate::CardFile);
    hand(o);
    if (j_.broken())
        return journal_failed();
    return done("handed", hand_page());
}

std::string Flow::hand_page() const
{
    bool sets_up = (j_.flow() == "install" && !j_.has("split")) || j_.has("unsplit");
    return fill(sets_up ? kHandOff : kHandOffReinstall, {rerun_word(true)});
}

std::string Flow::save_gpt(Adb& a, std::string& why)
{
    uint64_t n = 0;
    std::string primary, backup, size;
    GptTable t;
    int rc = -1;
    if (!sh(a, "cat /sys/block/mmcblk2/size", size, rc)) {
        why = "the disk size: " + a.error();
        return "";
    }
    if (rc != 0 || !fb_number(trimmed(size), n) || n <= kGptPrimarySectors + kGptBackupSectors) {
        why = "the disk size reads '" + trimmed(size) + "', exit " + std::to_string(rc);
        return "";
    }
    if (!dump_to(a, dump_disk_cmd(0, kGptPrimarySectors * kSector), kGptPrimarySectors * kSector, primary)) {
        why = "the primary table: " + a.error();
        return "";
    }
    why = gpt_parse(primary, t);
    if (!why.empty()) {
        why = "the primary table: " + why;
        return "";
    }
    std::string from = "unit";
    if (t.find("funeos")) {
        from.clear();
        for (const std::string& dir : {path_join(unit_dir(io_.data, key_), "gpt"), path_join(j_.folder(), "gpt")}) {
            std::string p, b;
            if (read_file(path_join(dir, kGptNames[0]), p) && gpt_original(p) &&
                read_file(path_join(dir, kGptNames[1]), b) && b.size() == kGptBackupSectors * kSector) {
                primary = p;
                backup = b;
                from = "pc";
                break;
            }
        }
        if (from.empty()) {
            primary.clear();
            std::string* to[2] = {&primary, &backup};
            for (int i = 0; i < 2 && why.empty(); i++) {
                std::string md5, name = kGptNames[i];
                uint64_t bytes = 0;
                if (!dump_to(a, "funeos-abrefill setup-gpt " + name + " " + kDumpMd5 + " 2>/dev/null",
                             (i ? kGptBackupSectors : kGptPrimarySectors) * kSector, *to[i])) {
                    why = "setup-gpt " + name + ": " + a.error();
                    break;
                }
                std::string sum = sh_text(a, std::string("cat ") + kDumpMd5);
                if (!parse_sum(sum, md5, bytes))
                    why = "setup-gpt " + name + ": its sum reads '" + sum + "'";
                else if (bytes != to[i]->size() || md5 != md5_of(*to[i]))
                    why = "setup-gpt " + name + ": " + std::to_string(to[i]->size()) + " bytes came with md5 " +
                          md5_of(*to[i]) + ", the player's sum reads " + std::to_string(bytes) + " bytes " + md5;
            }
            if (!why.empty())
                return "";
            from = "player";
        }
    } else if (!dump_to(a, dump_disk_cmd((n - kGptBackupSectors) * kSector, kGptBackupSectors * kSector),
                        kGptBackupSectors * kSector, backup)) {
        why = "the backup table: " + a.error();
        return "";
    }
    if (!gpt_original(primary)) {
        why = "the primary table is not the player's original one";
        return "";
    }
    if (backup.size() != kGptBackupSectors * kSector) {
        why = "the backup table is " + std::to_string(backup.size()) + " bytes";
        return "";
    }
    return keep_gpt({{kGptNames[0], primary}, {kGptNames[1], backup}}, why) ? from : "";
}

bool Flow::keep_gpt(const std::vector<std::pair<std::string, std::string>>& files, std::string& why)
{
    for (const std::string& dir : {path_join(unit_dir(io_.data, key_), "gpt"), path_join(j_.folder(), "gpt")}) {
        std::string have;
        if (read_file(path_join(dir, files[0].first), have) && gpt_original(have))
            continue;
        if (!make_dirs(dir, true, Found::Own)) {
            why = "cannot make " + dir;
            return false;
        }
        for (const auto& f : files)
            if (!write_file(path_join(dir, f.first), f.second, true)) {
                why = "cannot write " + path_join(dir, f.first);
                return false;
            }
    }
    return true;
}

bool Flow::dump_to(Adb& a, const std::string& cmd, uint64_t bytes, std::string& out)
{
    return a.exec(cmd, into(out, bytes), kDumpIdleMs, "", adb_rate_ms(kDumpIdleMs, bytes),
                  [&] { return io_.ui.cancelled(); });
}

std::string Flow::loader_line(Adb& a, const StockModel& m, const std::string& part)
{
    const StockPart* p = m.part(part);
    std::string data;
    if (!p || !dump_to(a, dump_cmd(part), p->size * kSector, data))
        return "";
    size_t at = data.find("U-Boot 2018.03"), end = at;
    if (at == std::string::npos)
        return "";
    while (end < data.size() && end - at < 120 && data[end] >= 0x20 && data[end] < 0x7f)
        end++;
    return data.substr(at, end - at);
}

Flow::Step Flow::parts_step(Adb& a, const Orientation& o, PartSet set)
{
    Step w;
    if (!unit_lock(a, w))
        return w;
    w = parts_run(a, o, set);
    unit_unlock(a);
    return w;
}

Flow::Step Flow::parts_run(Adb& a, const Orientation& o, PartSet set)
{
    std::string backup = run_file("funeos.backup");
    auto ended = [&] {
        std::string bk, st;
        return (sh_cat(a, backup, bk) && first_line(bk) == "skip") ||
               (sh_cat(a, run_file(instwords::kInstallFile), st) && first_line(st) != instwords::kHold);
    };
    auto skipped = [&] {
        j_.add("parts", "skipped_on_unit");
        note("The partition backup was skipped on the player.");
        return now();
    };
    if (ended())
        return skipped();
    std::string gpt;
    bool ok = dump_to(a, dump_disk_cmd(0, kGptPrimarySectors * kSector), kGptPrimarySectors * kSector, gpt);
    GptTable t;
    std::string why = ok ? gpt_parse(gpt, t) : a.error();
    if (!ok && io_.ui.cancelled())
        return cancelled();
    if (!why.empty())
        return fail("The player's partition table did not read (" + why + ").");
    uint64_t n = 0, b0 = 0, b1 = 0;
    std::string ns = sh_text(a, "cat /sys/block/mmcblk2/size"), s0 = sh_text(a, "cat /sys/block/mmcblk2boot0/size"),
                s1 = sh_text(a, "cat /sys/block/mmcblk2boot1/size");
    if (!fb_number(ns, n) || !fb_number(s0, b0) || !fb_number(s1, b1))
        return fail("The player's disk sizes did not read.");
    std::vector<std::string> missing;
    std::vector<PartItem> items = part_items(t, n, b0 * kSector, b1 * kSector, o, set, !t.find("funeos"), &missing);
    if (!missing.empty())
        return fail(no_stock_parts(missing));
    PartsInfo info;
    info.disk_sectors = n;
    info.disk_guid = guid_text(t.disk_guid);
    info.model = model();
    info.serial = serial_;
    info.orientation = o.text();
    info.tool = io_.version;
    info.date = utc_text(io_.clock.unix_s());
    progress_at_ = 0;
    BackupIo b{a, io_.clock, io_.log, folder_, [&] { return io_.ui.cancelled(); },
               [&](uint64_t done_bytes, uint64_t total) {
                   int pct = total ? (int)(done_bytes * 100 / total) : 100;
                   bool held = progress_at_ && io_.clock.now_ms() - progress_at_ < kProgressMs;
                   if (!held || done_bytes == total)
                       wait_line(fill(kPartsCopying, {std::to_string(pct)}));
                   if (held)
                       return;
                   progress_at_ = io_.clock.now_ms();
                   put_backup(a, {"copying", std::to_string(pct) + "%"});
               }};
    wait_line("Backing up the player's partitions. Leave the player on its waiting screen.");
    PartsResult r = backup_parts(b, items, info, ended);
    if (r.end == PartsEnd::Stopped)
        return cancelled();
    if (r.end == PartsEnd::Skipped)
        return skipped();
    if (r.end == PartsEnd::Failed)
        return !lost() && ended() ? skipped()
               : r.chunk          ? fail(r.why + " " + upper_first(rerun_word()) + ".")
                                  : fail("The partition backup to this computer stopped (" + r.why + ").");
    j_.add("parts", "done " + r.manifest_sha);
    put_backup(a, {"done"});
    j_.copy();
    return now();
}

bool Flow::pull_gpt(Adb& a, std::string& why)
{
    why.clear();
    std::string data[3];
    const uint64_t sectors[3] = {kGptPrimarySectors, kGptBackupSectors, kRecordSectors};
    if (!a.sync_start()) {
        why = "sync: " + a.error();
        return false;
    }
    for (int i = 0; i < 3 && why.empty(); i++) {
        std::string path = std::string(kSetupDir) + "/" + kGptNames[i];
        if (!a.recv(path, into(data[i], sectors[i] * kSector), adb_rate_ms(kAdbMsgMs, sectors[i] * kSector),
                    [&] { return io_.ui.cancelled(); }))
            why = path + ": " + a.error();
    }
    a.sync_end();
    if (!why.empty())
        return false;
    if (!gpt_original(data[0])) {
        why = std::string(kSetupDir) + "/" + kGptNames[0] + " is not the player's original table";
        return false;
    }
    if (data[1].size() != kGptBackupSectors * kSector) {
        why = std::string(kSetupDir) + "/" + kGptNames[1] + " is " + std::to_string(data[1].size()) + " bytes";
        return false;
    }
    return keep_gpt({{kGptNames[0], data[0]}, {kGptNames[1], data[1]}, {kGptNames[2], data[2]}}, why);
}

Flow::Readback Flow::readback(Adb& a, const Orientation& o)
{
    Readback b;
    const A105Release& rel = *rel_;
    struct Want {
        std::string part;
        const UptEntry* e;
    } wants[] = {{o.f_part("vbmeta"), rel.entry("vbmeta")},
                 {o.f_part("dtbo"), rel.dtbo_for(model())},
                 {o.f_part("boot"), rel.entry("boot")},
                 {o.f_part("system"), rel.entry("system")}};
    for (const Want& w : wants) {
        std::string data;
        b.part = w.part;
        b.upt = !w.e || !entry_bytes(rel, *w.e, data);
        if (b.upt)
            return b;
        b.want = md5_of(data);
        if (!unit_md5(a, w.part, w.e->size, b.got, kMd5BigMs, [&] { return io_.ui.cancelled(); }, &b.unread) ||
            b.got != b.want)
            return b;
    }
    return Readback();
}

Flow::Step Flow::reinstall(Adb& a, const Orientation& o, bool rec)
{
    if (rec) {
        Step mw;
        if (!model_check(a, mw, true))
            return mw;
    } else {
        std::string mode = first_line(sh_text(a, "cat " + run_file("funeos.mode")));
        if (mode != "normal")
            return mode_hold(a, mode);
        mode_seen(mode);
        std::string sc;
        sh_cat(a, run_file("funeos.stockcopy"), sc);
        std::string refused = copy_refused(sc);
        if (!refused.empty() && !refused_form(refused))
            return stop("stockcopy", "funeOS could not copy the parts it needs from Android (" + refused + ").");
        if (!refused.empty() && !j_.has("stockcopy")) {
            io_.log.line("stockcopy: " + refused);
            if (!j_.add("stockcopy", refused))
                return journal_failed();
            note(kStockCopyNote);
        }
        if (!j_.has("again") && !j_.has("crash_net")) {
            Step w;
            if (!crash_net(a, w))
                return w;
            if (!hb_moved_) {
                wait_line("funeOS is starting.");
                return again(kHbGapMs);
            }
        }
    }
    const StockModel* m = rows();
    if (!model_known(model()))
        return stop("model", model_note(model()));
    if (!m || m->relock.empty())
        return stop("rows", "There is no data for this NW-A105 model.");
    if (!j_.has("stock_checked")) {
        wait_line("Checking the player.");
        StockCheck c = check_stock_slot(a, *m, o, false, [&] { return io_.ui.cancelled(); });
        for (const std::string& l : c.reads)
            io_.log.line("stock read " + l);
        if (io_.ui.cancelled())
            return cancelled();
        if (!c.read_ok) {
            io_.log.line("stock read failed " + c.why);
            return fail(fill(kAndroidUnread, {io_.ui.retry(want_ == "install")}));
        }
        if (c.source_ok) {
            if (!j_.add("stock_verified"))
                return journal_failed();
        } else {
            io_.log.line("stock parts: vendor or m4_os of " + model() + " is not its stock row's");
            if (!sony_noted_)
                note(kStockPartsNote);
        }
        if (!c.unread.empty()) {
            if (!j_.add("relock_rows", "unread " + c.unread))
                return journal_failed();
        } else if (!c.mismatch.empty() && !c.old_form) {
            if (!j_.add("relock_rows", "differ " + c.mismatch))
                return journal_failed();
            note(kNoLockedRestore);
        }
        if (!j_.add("stock_checked"))
            return journal_failed();
    }
    RecView v;
    int src = -1;
    if (!sh(a, "funeos-abrefill show 2>&1", v.text, src))
        v.adb = a.error();
    int tries = -1;
    bool slots = false, own = false;
    for (const std::string& l : lines_of(v.text)) {
        std::string t = trimmed(l);
        if (t.rfind(instwords::kSlot, 0) != 0)
            continue;
        slots = true;
        if (!instwords::own_slot(t))
            continue;
        own = true;
        size_t at = t.find(instwords::kTries);
        if (at == std::string::npos)
            continue;
        std::string w = head_word(t.substr(at + strlen(instwords::kTries)));
        int n = 0;
        auto r = std::from_chars(w.data(), w.data() + w.size(), n);
        tries = r.ec == std::errc() && r.ptr == w.data() + w.size() && n >= 0 ? n : -1;
    }
    std::string why = tool_line(v.text);
    if (!slots && why == instwords::ab_error(instwords::kBadVersion))
        return fail("The player's boot record has a version that cannot be read (" + why +
                    "), so the install cannot read funeOS's boot tries.");
    bool record_bad = !slots && record_rewritten(why);
    if (record_bad && !j_.has("record_bad")) {
        io_.log.line("funeOS on the player cannot read the boot record: " + why);
        if (!j_.add("record_bad", why))
            return journal_failed();
        note(kBootRecordNote);
    }
    if (!slots && !record_bad)
        return fail(misc_words(v));
    if (!record_bad && !own && !j_.has("no_own")) {
        io_.log.line("funeOS on the player does not say which system is its own");
        if (!j_.add("no_own"))
            return journal_failed();
        note("funeOS does not say which system the player starts, so Android may start the next time the player "
             "restarts.");
    }
    if (own && tries < kTriesMin && !j_.has("tries")) {
        io_.log.line("funeOS boot tries " + (tries < 0 ? std::string("unread") : std::to_string(tries)) + ", under " +
                     std::to_string(kTriesMin));
        if (!j_.add("tries", std::to_string(tries)))
            return journal_failed();
        note("funeOS has too few start attempts left, so Android may start the next time the player restarts.");
    }
    std::string seq = sh_text(a, "cat /etc/funeos/seq");
    uint64_t unit_seq = 0;
    bool seq_read = fb_number(seq, unit_seq);
    if (!seq_read && !j_.has("seq_unread")) {
        io_.log.line("funeOS on the player reports an unknown version ('" + seq + "')");
        if (!j_.add("seq_unread", journal_shown(seq)))
            return journal_failed();
        note("The funeOS version on the player did not read, so this release may be older than the one on the "
             "player.");
    }
    if (!seq_read)
        unit_seq = 0;
    std::string older = seq_read ? older_stop(*rel_, unit_seq) : "";
    if (!older.empty())
        return stop("older", older);
    if (!rec && unit_seq > rel_->seq && !j_.has("floor"))
        left_mark(a, unit_seq);
    if (!j_.has("battery")) {
        std::string cap, cpath = std::string(kBatterySupply) + "/capacity";
        int crc = -1;
        bool cread = sh(a, "cat " + cpath, cap, crc) && crc == 0;
        std::string cline = cread && !first_line(cap).empty() ? first_line(cap) : "exit " + std::to_string(crc);
        int pct = cread ? battery_level(first_line(cap)) : -1;
        Step bw;
        if (!battery_ok(pct, cpath + ": " + cline, bw))
            return bw;
        if (!j_.add("battery", std::to_string(pct) + " " + unix_text()))
            return journal_failed();
    }
    if (!j_.has("floor") && !j_.add("floor", std::to_string(unit_seq)))
        return journal_failed();
    if (!j_.has("choices") && !j_.has("unsplit") && !j_.add("choices", "off all"))
        return journal_failed();
    if (!rec && !j_.has("parts") && !file_exists(path_join(folder_, "parts.txt"))) {
        Step w;
        if (!a105_unit(w))
            return w;
        if (!j_.has("gpt_pulled")) {
            std::string why;
            if (!pull_gpt(a, why))
                return io_.ui.cancelled()
                           ? cancelled()
                           : fail("The player's original partition table did not copy to this computer (" + why +
                                  ").");
            if (!j_.add("gpt_pulled"))
                return journal_failed();
        }
        return parts_step(a, o, PartSet::All);
    }
    if (!rec && !j_.has("parts") && !j_.add("parts", "kept"))
        return journal_failed();
    if (!j_.has("card") || j_.later("card_drop", "card")) {
        Step w;
        if (!unit_lock(a, w))
            return w;
        w = rec ? rec_card(a, o) : card_step(a, true);
        unit_unlock(a);
        return w;
    }
    if (!j_.add("to_fastboot"))
        return journal_failed();
    return to_fastboot(a);
}

bool Flow::rec_unmount(Adb& a, std::string& why)
{
    const std::string card = run_file("inst-card"), sys = run_file("inst-sys"), data = run_file("inst-data");
    std::string out;
    int rc = -1;
    if (!sh(a, "umount " + card + " 2> /dev/null; umount " + sys + " 2> /dev/null; umount " + data +
                   " 2> /dev/null; ! grep -qE ' (" + card + "|" + sys + "|" + data + ") ' /proc/mounts",
            out, rc)) {
        why = a.error();
        return false;
    }
    if (rc != 0)
        why = "a mount stays at " + card + ", " + sys + " or " + data;
    return rc == 0;
}

int Flow::card_volume(Adb& a, const std::string& disk, fd::CardLayout& lay, std::string& why)
{
    const std::string sys = "/sys/block/" + disk, pre = disk + "p";
    std::string out, total_text, lbs_text;
    int rc = -1;
    bool ran = sh(a, "echo t$(cat " + sys + "/size 2> /dev/null) l$(cat " + sys + "/queue/logical_block_size 2> " +
                         "/dev/null); for p in " + sys + "/" + pre + "*; do [ -e $p/start ] && echo ${p##*/} " +
                         "$(cat $p/start 2> /dev/null) $(cat $p/size 2> /dev/null); done; true",
                  out, rc);
    std::vector<std::string> rows = lines_of(out);
    std::istringstream first(rows.empty() ? "" : rows[0]);
    uint64_t total = 0, lbs = 512;
    if (!ran || rc != 0 || !(first >> total_text) || total_text[0] != 't' || !fb_number(total_text.substr(1), total)) {
        why = sys + "/size did not read (" + (ran ? journal_shown(out) : a.error()) + ")";
        return EIO;
    }
    if (!(first >> lbs_text) || lbs_text[0] != 'l' || !fb_number(lbs_text.substr(1), lbs))
        lbs = 512;
    std::vector<fd::CardPart> parts;
    for (size_t i = 1; i < rows.size(); i++) {
        std::istringstream row(rows[i]);
        std::string name, start, size;
        uint64_t n = 0;
        fd::CardPart p;
        if (!(row >> name >> start >> size) || name.compare(0, pre.size(), pre) != 0 ||
            !fb_number(name.substr(pre.size()), n) || !n || n > 256 || !fb_number(start, p.start) ||
            !fb_number(size, p.sectors))
            continue;
        p.n = (unsigned)n;
        parts.push_back(p);
    }
    std::sort(parts.begin(), parts.end(), [](const fd::CardPart& x, const fd::CardPart& y) { return x.n < y.n; });
    CardReader r(a, "/dev/" + disk, [&] { return io_.ui.cancelled(); });
    int e = fd::card_layout(r, parts, total, lbs, disk, &lay, &why);
    if (e && e != EAGAIN)
        why = "the card's " + why + " did not read";
    return e;
}

Flow::Step Flow::rec_card(Adb& a, const Orientation& o)
{
    const std::string card = run_file("inst-card"), sys = run_file("inst-sys"), retry = io_.ui.retry(true);
    std::string why, out;
    int rc = -1;
    auto said = [&] { return first_line(out).empty() ? "exit " + std::to_string(rc) : first_line(out); };
    auto unmounted = [&](const Step& w) {
        std::string left;
        if (rec_unmount(a, left))
            return w;
        if (lost())
            return reconnect();
        if (w.kind == 2) {
            io_.log.line("the card: " + left);
            return w;
        }
        return fail("The player's microSD card did not unmount (" + left + ").");
    };
    bool exfat = false;
    auto checked = [&](const std::string& cause) {
        io_.log.line("card check: " + cause);
#ifdef _WIN32
        const char* words = kCardCheckFirst;
#else
        const char* words = exfat ? kCardCheckFirstExfat : kCardCheckFirst;
#endif
        return unmounted(stop("card_check", fill(words, {dir_of(rel_->upt), rerun_word(), card_names(*rel_)})));
    };
    auto by_hand = [&](const std::string& cause) {
        io_.log.line("the card: exfat, " + cause);
        return unmounted(stop("card_exfat", fill(kCardExfat, {dir_of(rel_->upt), rerun_word(), card_names(*rel_)})));
    };
    Step w = unmounted(now());
    if (w.kind == 2)
        return w;
    std::string disk = sh_text(a, "for b in /sys/block/mmcblk*; do case $(readlink $b) in */" + std::string(kCardHost) +
                                      "/*) echo ${b##*/} ;; esac; done");
    if (disk.empty() || disk.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789") != std::string::npos ||
        !sh_ok(a, "test -b /dev/" + disk)) {
        if (lost())
            return reconnect();
        uint64_t sig = 0;
        file_size(rel_->sig, sig);
        present(Gate::CardFile, gate_text(Gate::CardFile, {std::to_string((rel_->size + sig + kMb - 1) / kMb)}));
        return again(kSlowMs);
    }
    drop(Gate::CardFile);
    const std::string held = "grep -qE '^/dev/" + disk + "(p[0-9]+)? ' /proc/mounts";
    if (sh_ok(a, held)) {
        wait_line(kCardCheck);
        return again(kSlowMs);
    }
    fd::CardLayout lay;
    int e = card_volume(a, disk, lay, why);
    if (lost())
        return reconnect();
    if (e && io_.ui.cancelled())
        return cancelled();
    if (e == EAGAIN) {
        if (wait_name_ != "card_layout")
            io_.log.line("the card: layout " + why);
        return bounded_wait("card_layout", kStartMs, kCardCheck, fill(kCardNoVolume, {rerun_word()}));
    }
    wait_done("card_layout");
    if (e) {
        io_.log.line("the card: " + why);
        return stop("card_copy", fill(kCardNotCopied, {why, retry}));
    }
    io_.log.line("the card: layout " + fd::card_layout_line(lay));
    const std::string type = fd::card_mount_type(lay.fs), dev = "/dev/" + lay.node;
    if (type.empty() || lay.node.empty())
        return stop("card_volume", fill(kCardNoVolume, {rerun_word()}));
    exfat = type == "exfat";
    if (!sh(a, "mkdir -p -m 700 " + card + " && mount -t " + type + " -o ro,nodev,nosuid,noexec " + dev + " " + card,
            out, rc) ||
        rc != 0) {
        if (lost())
            return reconnect();
        io_.log.line("the card: " + dev + " did not mount read only (" + said() + ")");
        return unmounted(stop("card_copy", fill(kCardNoWrite, {retry})));
    }
    why = card_files(a, card);
    if (lost())
        return reconnect();
    if (!why.empty() && io_.ui.cancelled())
        return unmounted(cancelled());
    w = unmounted(now());
    if (w.kind == 2)
        return w;
    if (why.empty())
        return j_.add("card", "ok " + card) ? now() : journal_failed();
    io_.log.line("the card: " + why);
    if (j_.get("card_pushed") == rel_->sha_hex)
        return stop("card_copy", fill(kCardNotCopied, {why, retry}));
    std::string part = o.f_part("system"),
                name = sh_text(a, "for u in /sys/class/block/mmcblk2p*/uevent; do grep -qx PARTNAME=" + part +
                                      " \"$u\" && sed -n 's/^DEVNAME=//p' \"$u\"; done");
    if (name.empty() || name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789") != std::string::npos) {
        if (lost())
            return reconnect();
        std::string cause = "no single " + part + " partition (" + journal_shown(name) + ")";
        return exfat ? by_hand(cause) : checked(cause);
    }
    std::string mount_sys =
        "mkdir -p -m 700 " + sys + " && mount -t squashfs -o ro,nodev,nosuid /dev/" + name + " " + sys;
    if (!sh(a, mount_sys, out, rc) || rc != 0) {
        if (lost())
            return reconnect();
        std::string cause = "/dev/" + name + " (" + part + ") did not mount (" + said() + ")";
        return exfat ? by_hand(cause) : checked(cause);
    }
    if (exfat) {
        std::string marker = sh_text(a, "if test -f " + sys + "/etc/funeos/exfat.rw; then echo yes; else echo no; fi");
        if (lost())
            return reconnect();
        if (marker != "yes")
            return by_hand(marker == "no"
                               ? "the installed funeOS does not write exfat"
                               : part + " /etc/funeos/exfat.rw did not read (" + journal_shown(marker) + ")");
        io_.log.line("the card: exfat, and the installed funeOS writes exfat (" + part + " /etc/funeos/exfat.rw)");
    }
    bool ran = sh(a, sys + "/usr/bin/funeos-fatck --probe " + dev + " --record " + run_file("inst-fat.none"), out, rc);
    if (lost())
        return reconnect();
    if (!ran || rc != 0)
        return checked("funeos-fatck --probe " + dev + (ran ? " exit " + std::to_string(rc) : ": " + a.error()));
    const std::string data = run_file("inst-data"), pend = data + "/funeos/fatfix.pend";
    std::string dname = sh_text(a, "for u in /sys/class/block/mmcblk2p*/uevent; do grep -qx PARTNAME=funeos \"$u\" && "
                                   "sed -n 's/^DEVNAME=//p' \"$u\"; done"),
                unread;
    if (dname.empty() || dname.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789") != std::string::npos)
        unread = "no single funeos partition (" + journal_shown(dname) + ")";
    else if (!sh(a, "mkdir -p -m 700 " + data + " && mount -t ext4 -o ro,noload,nodev,nosuid,noexec /dev/" + dname +
                        " " + data,
                 out, rc) ||
             rc != 0)
        unread = "/dev/" + dname + " did not mount (" + said() + ")";
    if (lost())
        return reconnect();
    if (!unread.empty()) {
        io_.log.line("card check: data unread, " + unread + "; the probe alone gates the card");
        if (!j_.has("data") && !j_.add("data", "unread"))
            return unmounted(journal_failed());
    } else {
        std::string held_fix = sh_text(a, "if [ ! -e " + pend + " ]; then echo none; elif x=$(cat " + pend +
                                              " 2> /dev/null); then [ -n \"$x\" ] && echo pend || echo none; else "
                                              "echo pend; fi");
        if (lost())
            return reconnect();
        if (held_fix != "none")
            return checked("/data/funeos/fatfix.pend " + (held_fix == "pend" ? std::string("holds a pending repair")
                                                                            : "did not read (" + held_fix + ")"));
        const std::string fmt = data + "/funeos/format.pend";
        bool fran = sh(a,
                       "if [ -e " + fmt + " ] && c=$(cat /sys/block/" + disk + "/device/cid) && [ -n \"$c\" ]; then " +
                           sys + "/usr/bin/funeos-fatck --fmtpend " + fmt + " --dev " + dev + " --cid \"$c\"; fi",
                       out, rc);
        if (lost())
            return reconnect();
        if (!fran || rc != 0)
            return checked("/data/funeos/format.pend " +
                           (fran ? "funeos-fatck --fmtpend exit " + std::to_string(rc) : a.error()));
    }
    std::string opts, optf = sys + (type == "exfat" ? "/etc/funeos/card.opts" : "/etc/funeos/vfat.opts");
    sh_cat(a, optf, opts);
    opts = first_line(opts);
    if (opts.empty() || opts.find_first_of(" '\"\\;&|$`") != std::string::npos)
        return lost() ? reconnect() : checked(optf + " reads " + journal_shown(opts));
    if (sh_ok(a, held)) {
        w = unmounted(now());
        if (w.kind == 2)
            return w;
        wait_line(kCardCheck);
        return again(kSlowMs);
    }
    std::string mount_once = "mount -t " + type + " -o " + opts + " " + dev + " " + card,
                mount_rw = "{ " + mount_once + " || { sleep 1; " + mount_once + "; }; } && grep -q ' " + card + " " +
                           type + " rw,' /proc/mounts";
    if (!sh(a, mount_rw, out, rc) || rc != 0) {
        if (lost())
            return reconnect();
        io_.log.line("the card: " + dev + " did not mount read write (" + said() + ")");
        w = unmounted(now());
        if (w.kind == 2)
            return w;
        if (sh_ok(a, held)) {
            wait_line(kCardCheck);
            return again(kSlowMs);
        }
        return stop("card_copy", fill(kCardNoWrite, {retry}));
    }
    w = card_push(a, card);
    if (lost())
        return w;
    return unmounted(w);
}

}
