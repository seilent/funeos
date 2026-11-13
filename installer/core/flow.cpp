#include "flow.h"

#include <algorithm>
#include <cstdio>
#include <sstream>

#include "../../player/lib/md5.h"
#include "../../player/sig/sig.h"
#include "adb.h"
#include "evidence.h"
#include "fastboot.h"
#include "lock.h"
#include "ops.h"
#include "os.h"

namespace fd::inst {

namespace {

constexpr uint64_t kAllowMs = 1000, kBatteryMs = 30000, kSpaceMs = 5000, kSlowMs = 2000, kConnectMs = 5000;
constexpr uint64_t kHbStillMs = 10000, kHbGapMs = 3000, kProgressMs = 2000, kSayMs = 30000;
constexpr uint64_t kStartMs = 40000, kHealthyMs = 900000, kOffBusMs = 60000;
constexpr uint64_t kSpaceSpare = 1ull << 30;
constexpr int kBatteryMin = 50, kTriesMin = 3;
constexpr int64_t kUnlockWaitS = (int64_t)(kFbUnlockMs / 1000) + 300;
constexpr uint64_t kFileWaitMs = 600000, kToFastbootMs = 60000, kGoneMs = 15000, kGoneStepMs = 500;
constexpr int kUnreadMax = 3, kLostMax = 10, kBootsMax = 4;
constexpr const char* kHardware = "icx1293";
constexpr uint64_t kNoAdbMs = 10000;
constexpr const char* kUsbOffWait = "funeOS turns USB debugging off on the player.";

std::vector<std::string> usb_off_lines()
{
    return {"f=/data/funeos/settings.ini",
            "b=/data/funeos/settings.ini.usbdebug",
            "s=/data/funeos/state.json",
            "/usr/bin/funeos.sh stop",
            "cp -p $f $b 2> /dev/null || rm -f $b",
            "grep -v '^usbDebug=' $f > $f.tmp 2> /dev/null",
            "echo usbDebug=off >> $f.tmp",
            "mv -f $f.tmp $f",
            "sync",
            "w=$(sed -n 's/^usbDebug=//p' $f | tail -n 1 | tr -d '\\r ')",
            "if [ \"$w\" = off ]",
            "then",
            "rm -f $b",
            "echo \"usbdebug: off written\"",
            "else",
            "[ ! -e $b ] || mv -f $b $f",
            "sync",
            "echo \"usbdebug: failed, read $w\"",
            "fi",
            "[ ! -f $s ] || sed 's/\"volume\":[0-9]*/\"volume\":0/' $s > $s.tmp",
            "[ ! -f $s.tmp ] || mv -f $s.tmp $s",
            "sync",
            "/usr/bin/funeos.sh restart"};
}

std::string lowered(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return s;
}


std::string first_line(const std::string& s) { return trimmed(s.substr(0, s.find('\n'))); }

std::string head_word(const std::string& s) { return s.substr(0, s.find(' ')); }

std::string gb(uint64_t n)
{
    char b[32];
    snprintf(b, sizeof b, "%.1f", (double)n / (1ull << 30));
    return b;
}

bool entry_bytes(const Release& r, const UptEntry& e, std::string& out)
{
    out.clear();
    FILE* f = open_file(r.upt, "rb");
    if (!f)
        return false;
    out.resize(e.size);
    bool ok = fseek(f, (long)e.off, SEEK_SET) == 0 && fread(&out[0], 1, e.size, f) == e.size;
    fclose(f);
    uint8_t sha[32];
    sig::sha256(out.data(), out.size(), sha);
    return ok && std::equal(sha, sha + 32, e.sha);
}

bool put_backup(Adb& a, const std::vector<std::string>& lines)
{
    std::string b = run_file("funeos.backup");
    std::string cmd = "grep -q '^hold ' " + run_file("funeos.setup") + " && printf '%s\\n'";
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

bool out_of_step(const FbReply& r)
{
    return r.status == FbStatus::Bad || r.status == FbStatus::Data ||
           (r.status == FbStatus::Fail && (r.text == "unknown command" || r.text == "buffer overflow"));
}

}

const char* part_set_name(PartSet p)
{
    switch (p) {
    case PartSet::All:
        return "all";
    case PartSet::NoStock:
        return "nostock";
    case PartSet::None:
        break;
    }
    return "none";
}

bool part_set_parse(const std::string& s, PartSet& p)
{
    for (PartSet x : {PartSet::All, PartSet::NoStock, PartSet::None})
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

std::string default_folder(const std::string& serial)
{
#ifdef _WIN32
    return path_join(path_join(home_dir(), "funeOS backup"), serial);
#else
    return path_join(path_join(home_dir(), "funeos-backup"), serial);
#endif
}

FlowResult Flow::install()
{
    want_ = "install";
    if (!io_.release)
        return {Outcome::Failed, "release", "No release to install.", "Nothing on the player was changed."};
    return run();
}

FlowResult Flow::restore(const std::string& how)
{
    want_ = how == "android" ? "r1" : how == "fastboot" ? "r2" : how == "locked" ? "r3" : "";
    if (want_.empty())
        return {Outcome::Failed, "usage", "restore android, fastboot or locked", ""};
    return run();
}

FlowResult Flow::run()
{
    run_id_ = random_hex(8);
    for (;;) {
        lost_at_ = usb_.lost;
        if (io_.ui.cancelled()) {
            end_cleanup();
            return cancelled().res;
        }
        Seen s = look();
        Step st = s.kind == UnitKind::None ? wait_state(s) : dispatch(s);
        if (bound_ && j_.broken())
            return journal_failed().res;
        if (st.kind == 2)
            return st.res;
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

Flow::Step Flow::now()
{
    Step s;
    s.kind = 1;
    return s;
}

Flow::Step Flow::reconnect()
{
    if (flash_done()) {
        io_.log.line("the player left the bus after the F writes: a restart");
        if (none_.empty())
            none_line(kAfterWrites);
        return again(kSlowMs);
    }
    io_.log.line("the connection to the player was lost in this step");
    present(Gate::Wait, kUnplugged);
    return again(kSlowMs);
}

bool Flow::waited(const std::string& what, uint64_t ms)
{
    uint64_t& at = waits_[what];
    if (!at)
        at = io_.clock.now_ms() + 1;
    return io_.clock.now_ms() + 1 - at >= ms;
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

Flow::Step Flow::fail(const std::string& text)
{
    if (lost())
        return reconnect();
    if (bound_)
        j_.add("error", text);
    io_.log.line("error: " + text);
    Step s;
    s.kind = 2;
    s.res = {Outcome::Failed, "error", text, state_name()};
    return s;
}

Flow::Step Flow::soft_fail(const std::string& text)
{
    if (lost())
        return reconnect();
    if (++soft_ < 3) {
        io_.log.line("again after: " + text);
        return again(kSlowMs);
    }
    soft_ = 0;
    return fail(text);
}

Flow::Step Flow::done(const std::string& key)
{
    Step s;
    s.kind = 2;
    s.res = {Outcome::Done, key, "", state_name()};
    if (bound_)
        j_.copy();
    return s;
}

Flow::Step Flow::journal_failed()
{
    std::string text = "The installer's journal did not write (" + j_.last_error() +
                       "). Free space on that drive, then run this again.";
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
    if (!bound_)
        return "Nothing on the player was changed.";
    if (kind_ == "r1" || kind_ == "r2" || kind_ == "r3")
        return j_.has("done") || j_.has("full_stock_restored") ? "Android runs on the player."
               : j_.has("locked")                             ? "The player is locked again and starts Android."
               : j_.has("gpt_written")                        ? "The original partition table is back; Android starts."
                                                              : "funeOS is on the player as before.";
    if (j_.has("done"))
        return "funeOS runs on the player.";
    if (flash_done())
        return "funeOS is on the player's other copy; Android stays on its own copy.";
    if (j_.has("flash_F"))
        return "The player is unlocked; Android starts from its own copy.";
    if (j_.has("unlock_start"))
        return "The player is unlocked or unlocking; Android starts as new.";
    if (j_.has("to_fastboot"))
        return "The player is in its loader; Android is unchanged.";
    return "Nothing on the player was changed.";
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

void Flow::wait_line(const std::string& text) { show(Gate::Wait, {text}); }

void Flow::note(const std::string& text)
{
    io_.log.line("note: " + text);
    io_.ui.say(text);
}

void Flow::none_line(const std::string& text) { none_ = text; }

Seen Flow::look()
{
    Seen s;
    bool loader = bound_ && (journal_unlock_running(j_) || journal_lock_running(j_));
    UnitPick p = unit_pick(io_.usb.list(), io_.data, serial_, loader);
    if (!p.state.empty()) {
        s.state = p.state;
        return s;
    }
    const UsbDevice& d = p.dev;
    std::string mine = serial_.size() >= 4 ? serial_.substr(serial_.size() - 4) : "";
    for (char& c : mine)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    UnitKind k = p.kind;
    bool full = k != UnitKind::Funeos && k != UnitKind::FuneosNoAdb && d.serial.size() > 4;
    bool other = full ? lowered(d.serial) != lowered(serial_) : !unit_tail(d).empty() && unit_tail(d) != mine;
    if (!mine.empty() && other) {
        s.state = "other-serial";
        s.dev = d;
        return s;
    }
    if (d.access == UsbError::Access && k != UnitKind::StockRecovery) {
#ifdef _WIN32
        s.state = "busy";
#else
        s.state = "noperm";
#endif
        return s;
    }
    if (d.access == UsbError::NoDriver && k != UnitKind::StockMtp && k != UnitKind::StockRecovery) {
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
    if (s.state == "none") {
        if (!none_since_)
            none_since_ = io_.clock.now_ms() + 1;
        if (want_ == "r2" && io_.clock.now_ms() + 1 - none_since_ >= kToFastbootMs) {
            show(Gate::ToFastboot);
        } else if (!seen_) {
            show(Gate::Plug);
        } else if (none_ == kAfterWrites && flash_done() && io_.clock.now_ms() + 1 - none_since_ >= kOffBusMs) {
            wait_line(kUnplugged);
        } else {
            std::string t = none_.empty() ? std::string(kScreenOff) : none_ + " " + kScreenOff;
            wait_line(t);
        }
        return again();
    }
    none_since_ = 0;
    if (s.state == "two-units")
        show(Gate::One);
    else if (s.state == "other-serial")
        show(Gate::Same, {s.dev.serial});
    else if (s.state == "noperm")
        show(Gate::Udev, {udev_command()});
    else if (s.state == "busy")
        show(Gate::Busy);
    else if (s.state == "nodriver")
        no_driver(s.dev);
    return again(s.state == "busy" || s.state == "noperm" || s.state == "nodriver" ? kSlowMs : 1000);
}

bool Flow::adb_up(const Seen& s, Adb& a, Step& w, bool auth)
{
    UsbError e = a.open(s.dev);
    if (e != UsbError::Ok) {
        w = open_failed(e, s.dev);
        return false;
    }
    AdbState st = a.connect(auth ? &io_.key : nullptr, kConnectMs);
    while (st == AdbState::NeedAllow) {
        std::string fp = io_.key.fingerprint();
        show(Gate::Allow, {fp.substr(fp.size() > 8 ? fp.size() - 8 : 0)});
        if (io_.ui.cancelled()) {
            a.close();
            w = cancelled();
            return false;
        }
        io_.ui.tick();
        st = a.wait_allow(kAllowMs);
    }
    if (st != AdbState::Connected) {
        a.close();
        w = again();
        return false;
    }
    if (gate_ == Gate::Allow)
        gate_ = Gate::None;
    if ((s.kind != UnitKind::Funeos && !s.dev.serial.empty()) || s.dev.id != unread_id_) {
        unread_ = 0;
        unanswered_ = 0;
        unread_id_ = s.dev.id;
    }
    if ((s.kind == UnitKind::Funeos || (bound_ && s.dev.serial.empty())) && !adb_ours(a, s)) {
        a.close();
        w = again();
        return false;
    }
    seen_outside();
    return true;
}

bool Flow::adb_ours(Adb& a, const Seen& s)
{
    std::string serial, cmdline;
    bool fune = s.kind == UnitKind::Funeos;
    if (fune && sh_cat(a, "/proc/cmdline", cmdline)) {
        serial = cmdline_value(cmdline, "androidboot.serialno");
        std::string hw = cmdline_value(cmdline, "androidboot.hardware");
        if (hw != kHardware) {
            io_.log.line("adb device " + s.dev.id + " is not an NW-A105 (cmdline hardware '" + hw + "')");
            show(Gate::NotA105);
            return false;
        }
    } else if (!fune) {
        serial = sh_text(a, "getprop ro.serialno");
    }
    if (serial.empty()) {
        bool answered = !fune || sh_text(a, "echo ok") == "ok";
        unanswered_ = answered ? 0 : unanswered_ + 1;
        if (!answered && unanswered_ < kLostMax) {
            io_.log.line("adb device " + s.dev.id + ": the session was lost, read again");
            return false;
        }
        if (unread_ + 1 < kUnreadMax) {
            unread_++;
            io_.log.line("adb device " + s.dev.id + ": serial unread, read again");
            return false;
        }
        if (unread_ + 1 == kUnreadMax) {
            unread_++;
            io_.log.line("adb device " + s.dev.id + ": serial unread, replug");
        }
        present(Gate::Reconnect, gate_text(Gate::Reconnect));
        return false;
    }
    unread_ = 0;
    unanswered_ = 0;
    if (gate_ == Gate::Reconnect)
        gate_ = Gate::None;
    if (!bound_ || lowered(serial) == lowered(serial_))
        return true;
    io_.log.line("adb device " + s.dev.id + " reads serial " + serial + ", not this run's player");
    show(Gate::Same, {serial});
    return false;
}

bool Flow::fb_ours(Fastboot& fb, const Seen& s, Step& w)
{
    if (fb.busy_unlock() && !s.dev.serial.empty())
        return true;
    FbProbe p = fb.busy_unlock() ? fb.identify(serial_) : fb.probe();
    if (p == FbProbe::Ours)
        return true;
    if (p == FbProbe::Desync) {
        w = desync(fb, fb.probe_text(), false);
        return false;
    }
    std::string other = fb.serial().empty() ? "unknown" : fb.serial();
    fb.close();
    if (p == FbProbe::Silent) {
        w = power_off();
        return false;
    }
    show(Gate::Same, {other});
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
    std::string line;
    for (char c : what)
        if ((unsigned char)c >= 0x20 && c != 0x7f)
            line += c;
    bool twice = j_.later("desync", "run");
    io_.log.line("fastboot out of step: " + line);
    if (!j_.add("desync", line)) {
        fb.close();
        return journal_failed();
    }
    if (twice) {
        fb.close();
        return fail("the player's loader is out of step: " + line);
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

Flow::Step Flow::leave_fastboot(Fastboot& fb)
{
    none_line("");
    for (int i = 0; i < 2; i++) {
        fb.reboot();
        if (gone(fb.id())) {
            fb.close();
            return again();
        }
    }
    fb.close();
    return power_off();
}

bool Flow::gone(const std::string& id)
{
    for (uint64_t t = 0;; t += kGoneStepMs) {
        bool there = false;
        for (const UsbDevice& d : usb_.list())
            there = there || (d.id == id && unit_kind(d) == UnitKind::Fastboot);
        if (!there)
            return true;
        if (t >= kGoneMs)
            return false;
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

void Flow::seen_outside()
{
    if (bound_ && fb_blocked())
        j_.add("desync_clear", unix_text());
}

Flow::Step Flow::open_failed(UsbError e, const UsbDevice& d)
{
#ifdef _WIN32
    bool busy = e == UsbError::Busy || e == UsbError::Access;
    if (e == UsbError::NoDriver)
        no_driver(d);
#else
    (void)d;
    bool busy = e == UsbError::Busy;
    if (e == UsbError::Access)
        show(Gate::Udev, {udev_command()});
#endif
    if (busy)
        show(Gate::Busy);
    return again(busy || e == UsbError::Access || e == UsbError::NoDriver ? kSlowMs : 1000);
}

void Flow::no_driver(const UsbDevice& d)
{
    io_.ui.driver(d);
    if (!lost())
        present(Gate::Driver, no_driver_text(d));
}

bool Flow::bind(const std::string& serial, std::string& why)
{
    serial_ = serial;
    if (!j_.open(path_join(unit_dir(io_.data, serial), kJournalFile), why))
        return false;
    if (j_.lines().empty()) {
        std::string from = !io_.folder.empty() ? io_.folder : default_folder(serial), lwhy;
        if (file_exists(path_join(from, kJournalFile))) {
            if (j_.load_copy(from, serial, lwhy))
                note("Loaded the journal from " + from + ".");
            else
                io_.log.line("journal copy not loaded: " + lwhy);
        }
    }
    if (!j_.bind_unit(serial, why))
        return false;
    io_.log.open(log_path(io_.data, io_.clock.unix_s(), serial));
    bound_ = true;
    return true;
}

bool Flow::begin(bool funeos, const std::string& mode)
{
    std::string open = j_.flow_open() ? j_.flow() : "";
    int64_t t = io_.clock.unix_s();
    if (want_ == "install") {
        if (open == "install" || open == "reinstall") {
            kind_ = open;
        } else {
            if (funeos && mode != "normal" && mode != "setup")
                return false;
            kind_ = funeos && mode == "normal" ? "reinstall" : "install";
            std::string last;
            for (auto it = j_.lines().rbegin(); it != j_.lines().rend(); ++it)
                if (journal_closes(it->first)) {
                    if (it->first == "stop")
                        last = head_word(it->second);
                    break;
                }
            bool again = j_.kept("install_again").empty() &&
                         last == (kind_ == "install" ? "went_back" : "crash_net");
            j_.start(kind_, run_id_, t);
            if (again) {
                j_.add("again", "1");
                j_.add("install_again", std::to_string(t));
            }
        }
    } else {
        kind_ = want_;
        if (open != want_)
            j_.start(kind_, run_id_, t);
    }
    folder_ = !io_.folder.empty() ? io_.folder : !j_.folder().empty() ? j_.folder() : default_folder(serial_);
    if (j_.folder() != folder_)
        j_.set_folder(folder_);
    if (io_.release && want_ == "install") {
        std::string line = io_.release->sha_hex + " " + io_.release->version + " " + std::to_string(io_.release->seq);
        if (j_.get("release") != line)
            j_.add("release", line);
    }
    io_.log.line("flow " + kind_ + " for " + serial_);
    return true;
}

Flow::Step Flow::unstarted(const std::string& mode)
{
    if (mode == "charger")
        show(Gate::Charger);
    else if (mode == "recovery")
        show(Gate::RecMenu);
    else
        wait_line("funeOS is starting.");
    return again();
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
    return f.rfind("done ", 0) == 0 && io_.release && f.substr(5) == io_.release->sha_hex;
}

bool Flow::after_wipe() const { return j_.has("unlock_start") || j_.has("gpt_written") || j_.has("locked"); }

Flow::StockProps Flow::props(Adb& a)
{
    StockProps p;
    p.model = sh_text(a, "getprop ro.product.vendor.name");
    p.version = sh_text(a, "getprop ro.build.display.id");
    p.slot = sh_text(a, "getprop ro.boot.slot_suffix");
    p.serial = sh_text(a, "getprop ro.serialno");
    p.locked = sh_text(a, "getprop ro.boot.flash.locked");
    p.oem = sh_text(a, "getprop sys.oem_unlock_allowed");
    reads_.push_back("android " + p.model + " " + p.version + " slot " + p.slot + " locked " + p.locked + " oem " + p.oem);
    return p;
}

Flow::Step Flow::noadb_step(const Seen& s)
{
    if (bound_ && j_.get("usb_debug").rfind("asked", 0) == 0) {
        uint64_t now = io_.clock.now_ms() + 1;
        if (!noadb_at_)
            noadb_at_ = now;
        if (now - noadb_at_ < kNoAdbMs) {
            wait_line(kUsbOffWait);
            return again();
        }
        Orientation o = recorded();
        j_.add("usb_debug", "off " + s.dev.serial + " " + unix_text());
        j_.add("done", unix_text());
        if (o.valid())
            j_.add("kept", "done " + o.text() + " " + unix_text());
        return done("done");
    }
    return stop("noadb", std::string("funeOS on the player has no adb interface: ") + kNoAdbNote + ".");
}

Flow::Step Flow::dispatch(const Seen& s)
{
    seen_ = true;
    none_since_ = 0;
    if (s.kind == UnitKind::FuneosNoAdb)
        return noadb_step(s);
    if (!bound_ || kind_.empty()) {
        std::string serial = s.dev.serial, fmode;
        if (s.kind == UnitKind::Funeos) {
            Adb a(usb_, io_.clock, io_.log);
            Step w;
            if (!adb_up(s, a, w, false))
                return w;
            std::string cmdline, mode;
            sh_cat(a, "/proc/cmdline", cmdline);
            sh_cat(a, run_file("funeos.mode"), mode);
            a.close();
            serial = cmdline_value(cmdline, "androidboot.serialno");
            fmode = !cmdline_has(cmdline, "skip_initramfs")                      ? "recovery"
                    : cmdline_value(cmdline, "androidboot.mode") == "charger" ? "charger"
                                                                               : first_line(mode);
        }
        if (serial.empty())
            return again();
        std::string why;
        if (!bound_ && !bind(serial, why))
            return fail(why);
        if (!begin(s.kind == UnitKind::Funeos, fmode))
            return unstarted(fmode);
        if (!j_.add("run", run_id_ + " " + unix_text()))
            return journal_failed();
    }
    if (s.kind == UnitKind::StockMtp || s.kind == UnitKind::StockRecovery)
        seen_outside();
    if (kind_ == "r1" || kind_ == "r2" || kind_ == "r3")
        return restore_dispatch(s);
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
    if (!p.slot.empty() && !p.model.empty())
        props_seen_ = true;
    else if (props_seen_ || !model().empty() || ++props_empty_ < kUnreadMax)
        return again();
    if (!model_known(p.model))
        return stop("model", p.model.empty() ? gate_text(Gate::NotA105) : model_note(p.model));
    const StockModel* m = io_.stock.find(p.model);
    if (!m || m->version.empty() || m->relock.empty())
        return stop("rows", "This installer has no stock rows for " + p.model + ".");
    Orientation run = Orientation::stock_on(p.slot);
    Orientation rec = recorded();
    if (!run.valid())
        return fail("Android reports no slot ('" + p.slot + "')");
    if (rec.valid() && run.s() != rec.s()) {
        if (m && p.version == m->version && !j_.has("unlock_start"))
            return stop("outside_update", kStopOutsideUpdate);
        none_line(kToLoader);
        a.reboot_bootloader();
        return again();
    }
    if (flash_done()) {
        if (j_.has("bounce"))
            return stop("went_back", j_.has("again") || !j_.kept("install_again").empty() ? kStopWentBackAgain
                                                                                           : kStopWentBack);
        j_.add("bounce", unix_text());
        none_line(kToLoader);
        a.reboot_bootloader();
        return again();
    }
    if (p.oem == "0" && !j_.has("unlock_done")) {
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
    if (kind_ == "reinstall") {
        none_line(kToLoader);
        a.reboot_bootloader();
        return again();
    }
    std::string ch = j_.get("choices");
    bool internal = head_word(ch) == "on";
    PartSet parts = PartSet::All;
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
        if (!c.internal && !io_.ui.ask(Ask::NoInternal, "Internal storage is not backed up. The unlock erases it."))
            return now();
        if (c.parts == PartSet::None &&
            !io_.ui.ask(Ask::NoParts, "No partition backup. Restoring Android then needs the files on the player."))
            return now();
        if (!c.folder.empty() && c.folder != folder_) {
            folder_ = c.folder;
            j_.set_folder(folder_);
        }
        j_.add("choices", std::string(c.internal ? "on" : "off") + " " + part_set_name(c.parts));
        return now();
    }
    part_set_parse(ch.substr(ch.find(' ') + 1), parts);
    if (internal && !walked_ && !j_.has("internal")) {
        std::string why;
        if (!walk_tree(a, kSdcard, walk_, why))
            return fail("internal storage list: " + why);
        walked_ = true;
    }
    if (!j_.has("space")) {
        const StockModel* r = rows();
        uint64_t need = (internal ? total_bytes(walk_) : 0) + kSpaceSpare +
                        (parts != PartSet::None && r ? part_estimate(*r, parts == PartSet::All) : 0);
        uint64_t have = io_.free ? io_.free(folder_) : free_space(folder_);
        if (have < need) {
            show(Gate::Space, {gb(need), folder_, gb(have)});
            return again(kSpaceMs);
        }
        j_.add("space", "ok");
    }
    if (internal && !j_.has("internal")) {
        std::string why;
        if (!walked_ && !walk_tree(a, kSdcard, walk_, why))
            return fail("internal storage list: " + why);
        walked_ = true;
        uint64_t said = io_.clock.now_ms();
        BackupIo b{a, io_.clock, io_.log, folder_, [&] { return io_.ui.cancelled(); },
                   [&](uint64_t n, uint64_t total) {
                       if (io_.clock.now_ms() - said < kSayMs)
                           return;
                       said = io_.clock.now_ms();
                       note("Backing up files: " + gb(n) + " of " + gb(total) + " GB");
                   }};
        InternalResult r = backup_internal(b, walk_);
        if (r.stopped)
            return cancelled();
        if (!r.ok)
            return fail("internal storage backup: " + r.why);
        std::string list;
        for (const std::string& u : r.unverified)
            list += u + "\n";
        if (!r.unverified.empty() && !io_.ui.ask(Ask::Unreadable, list))
            return cancelled();
        j_.add("internal", "done " + std::to_string(r.files) + " " + std::to_string(r.bytes) + " " + r.manifest_sha);
        j_.copy();
    }
    if (!internal && !j_.has("internal"))
        j_.add("internal", "skip");
    if (!j_.has("to_fastboot")) {
        if (!io_.ui.ask(Ask::Erase, "funeOS goes on the player's other Android copy. The unlock erases the player's "
                                    "internal storage and Android's settings. Erase and go on?"))
            return cancelled();
        if (!j_.add("to_fastboot"))
            return journal_failed();
    }
    none_line(kToLoader);
    a.reboot_bootloader();
    return again();
}

Flow::Step Flow::preflight(Adb& a, const StockProps& p, const Orientation& run)
{
    const StockModel* m = io_.stock.find(p.model);
    if (!version_ok(p.version))
        return fail("Android's version reads '" + p.version + "'");
    int c = version_cmp(p.version, m->version);
    if (c < 0)
        return stop("update_first", fill(kStopUpdateFirst, {m->version}));
    if (c > 0)
        return stop("newer", kStopNotSupported);
    if (j_.has("again")) {
        Orientation kept = Orientation::parse(j_.kept("orientation"));
        if (kept.valid() && kept != run)
            return stop("outside_update", kStopOutsideUpdate);
        if (!j_.kept("model").empty() && j_.kept("model") != p.model)
            return stop("model_changed", "This player now reports another model (" + p.model + ").");
    }
    if (!recorded().valid()) {
        j_.add("orientation", run.text());
        j_.add("model", p.model);
        j_.add("stock_S", p.version + " " + unix_text());
    }
    std::string level;
    for (const std::string& l : lines_of(sh_text(a, "dumpsys battery")))
        if (trimmed(l).rfind("level:", 0) == 0)
            level = trimmed(trimmed(l).substr(6));
    int pct = level.empty() || level.find_first_not_of("0123456789") != std::string::npos ? -1 : std::stoi(level);
    if (pct >= 0 && pct < kBatteryMin) {
        show(Gate::Battery, {std::to_string(pct)});
        return again(kBatteryMs);
    }
    if (j_.has("again")) {
        std::string ch = j_.kept("choices");
        PartSet ps = PartSet::All;
        part_set_parse(ch.substr(ch.find(' ') + 1), ps);
        j_.add("choices", std::string("off ") + part_set_name(ps));
        j_.add("space", "ok");
        j_.add("internal", "skip");
    } else if (!walked_) {
        std::string why;
        if (!walk_tree(a, kSdcard, walk_, why))
            return fail("internal storage list: " + why);
        walked_ = true;
    }
    j_.add("preflight", "done");
    return now();
}

Flow::Step Flow::fastboot_step(const Seen& s)
{
    bool busy = journal_unlock_running(j_);
    Fastboot fb(usb_, io_.clock, io_.log);
    UsbError e = fb.open(s.dev, busy, serial_);
    if (e != UsbError::Ok)
        return open_failed(e, s.dev);
    if (busy)
        return busy_unlock(fb, s);
    Step w;
    if (!fb_ours(fb, s, w))
        return w;
    if (fb_blocked())
        return leave_blocked(fb);
    bool ok = false;
    FbReply u = fb.getvar("unlocked");
    if (!u.ok()) {
        fb.close();
        return u.status == FbStatus::Timeout      ? again()
               : u.status == FbStatus::OutTimeout ? power_off()
                                                  : soft_fail("getvar unlocked: " + fb_reply_text(u));
    }
    std::string unlocked = u.text;
    if (gate_ == Gate::PowerOff)
        gate_ = Gate::None;
    if (kind_ == "install" && !j_.has("to_fastboot")) {
        none_line("");
        fb.reboot();
        return again();
    }
    Orientation o = recorded();
    if (unlocked == "no") {
        if (kind_ == "reinstall")
            return fail("the player's loader is locked");
        return unlock(fb, o);
    }
    if (unlocked != "yes")
        return fail("getvar unlocked reads " + unlocked);
    if (!j_.has("unlock_done")) {
        if (kind_ == "install" && !j_.has("unlock_start") && !j_.has("again") && !kept_record(j_) &&
            j_.kept("f_state").empty())
            note(kUncheckedCopy);
        j_.add("unlock_done", unix_text());
    }
    if (!o.valid()) {
        fb.reboot();
        return again();
    }
    if (!flash_done())
        return flash_f(fb, o);
    if (j_.has("bounce") && slot_index(fb_var(fb, "current-slot", ok)) != o.f()) {
        FbReply r = fb.set_active(o.f_slot());
        if (!r.ok())
            return r.status == FbStatus::Fail ? fail("set_active: " + fb_reply_text(r))
                                              : soft_fail("set_active: " + fb_reply_text(r));
        if (slot_index(fb_var(fb, "current-slot", ok)) != o.f())
            return fb.tainted() ? soft_fail("current-slot: no answer")
                                : fail("the funeOS copy is not active after set_active");
    }
    none_line(kAfterWrites);
    fb.reboot();
    return again();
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
        return again();
    }
    if (!j_.has("f_state") && !j_.has("again")) {
        FState f;
        bool kept = f_state_before_unlock(j_, f);
        if (!kept) {
            f = read_f_state(fb, o);
            if (!f.ok)
                return fb.tainted() ? soft_fail("the slot questions: no answer")
                                    : fail("the loader did not answer the slot questions");
        }
        j_.add("f_state", f_state_text(f));
        reads_.push_back(std::string(kept ? "f_state kept " : "f_state ") + f_state_text(f));
        if (f_never_used(f, o) && !kept_record(j_))
            return stop("never_used", kStopNeverUsed);
    }
    int ability = fb_ability(fb.unlock_ability());
    if (lost())
        return reconnect();
    if (fb.tainted())
        return soft_fail("get_unlock_ability: no answer");
    if (ability != 1) {
        oem_wait_ = true;
        none_line("");
        fb.reboot();
        return again();
    }
    wait_line(kUnlocking);
    if (!j_.add("unlock_start", unix_text()))
        return journal_failed();
    FbReply r = fb.oem_unlock();
    if (r.status == FbStatus::Fail)
        return stop("unlock", "The player refused the unlock: " + r.text);
    if (!r.ok())
        return again();
    bool ok = false;
    std::string v = fb_var(fb, "unlocked", ok);
    j_.add("unlock_done", (ok && v == "yes" ? std::string() : std::string("no ")) + unix_text());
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
        return part == "userdata" || part == "gpt";
    if (kind_ == "r3")
        return part == o.f_part("vbmeta") || (!release_build() && !io_.dev_boot_stock.empty() && part == o.s_part("boot"));
    return false;
}

bool Flow::write(Fastboot& fb, const std::string& part, const std::string& data, Step& w)
{
    if (!allowed(part)) {
        w = fail("writing " + part + " is not on this flow's write list");
        return false;
    }
    bool zero = std::all_of(data.begin(), data.end(), [](char c) { return c == 0; });
    if ((part == "misc" && (data.size() != kMiscZero || !zero)) ||
        (part == "userdata" && (data.size() != kUserdataHead || !zero))) {
        w = fail("writing " + part + " takes only its zero write");
        return false;
    }
    std::string none = "writing " + part + ": no answer";
    for (int attempt = 0;; attempt++) {
        if (fb.tainted()) {
            w = soft_fail(none);
            return false;
        }
        if (!j_.add("fb_write", "start " + part + " " + std::to_string(data.size()) + " " + unix_text())) {
            w = journal_failed();
            return false;
        }
        FbReply r = fb.download((const uint8_t*)data.data(), data.size());
        if (!r.ok()) {
            j_.add("fb_write", "done " + part);
            bool off = r.after_data ? r.status == FbStatus::Fail || out_of_step(r)
                                    : r.status != FbStatus::Usb && r.status != FbStatus::OutTimeout;
            w = off ? desync(fb, "download " + part + ": " + fb_reply_text(r), true) : soft_fail(none);
            return false;
        }
        r = fb.command("flash:" + part, fb_flash_ms(data.size()));
        if (r.status == FbStatus::Timeout || r.status == FbStatus::Usb) {
            w = soft_fail(none);
            return false;
        }
        j_.add("fb_write", "done " + part);
        if (r.ok())
            return true;
        if (out_of_step(r)) {
            w = desync(fb, "flash:" + part + ": " + fb_reply_text(r), true);
            return false;
        }
        if (r.status != FbStatus::Fail) {
            w = soft_fail(none);
            return false;
        }
        if (attempt > 0) {
            w = fail("writing " + part + ": " + fb_reply_text(r));
            return false;
        }
    }
}

Flow::Step Flow::flash_f(Fastboot& fb, const Orientation& o)
{
    const Release& rel = *io_.release;
    const UptEntry* dt = rel.dtbo_for(model());
    const UptEntry* vb = rel.entry("vbmeta");
    const UptEntry* bo = rel.entry("boot");
    const UptEntry* sy = rel.entry("system");
    if (!dt || !vb || !bo || !sy)
        return fail("no a105.upt entries for " + model());
    bool ok = false;
    std::string cur = fb_var(fb, "current-slot", ok);
    reads_.push_back("current-slot " + cur);
    for (int i = 0; i < 2; i++) {
        SlotVars v = slot_vars(fb, i);
        reads_.push_back("slot " + slot_letter(i) + " successful " + v.successful + " tries " + std::to_string(v.tries) +
                         " unbootable " + v.unbootable);
    }
    std::string why = stock_fallback(slot_vars(fb, o.s()), j_.has("stock_S"), j_.has("stock_verified"));
    if (fb.tainted())
        return soft_fail("the slot reads: no answer");
    if (!why.empty())
        return stop("fallback", "Android's copy cannot be the fallback: " + why + ".");
    uint64_t vbs = 0, dts = 0, bos = 0, sys = 0, mis = 0, kept = 0;
    if (!part_bytes(fb, o.f_part("vbmeta"), vbs) || !part_bytes(fb, o.f_part("dtbo"), dts) ||
        !part_bytes(fb, o.f_part("boot"), bos) || !part_bytes(fb, o.f_part("system"), sys) ||
        !part_bytes(fb, "misc", mis))
        return fb.tainted() ? soft_fail("the partition sizes: no answer")
                            : fail("the loader did not give the partition sizes");
    if (vb->size > vbs || dt->size > dts || bo->size > bos || sy->size > sys || mis < kMiscZero)
        return fail("an a105.upt entry is larger than its partition");
    bool data_kept = part_bytes(fb, "funeos", kept);
    if (fb.tainted())
        return soft_fail("the partition sizes: no answer");
    std::string vbd, dtd, bod, syd;
    if (!entry_bytes(rel, *vb, vbd) || !entry_bytes(rel, *dt, dtd) || !entry_bytes(rel, *bo, bod) ||
        !entry_bytes(rel, *sy, syd))
        return fail("a105.upt changed since it was checked");
    if (!j_.add("flash_F", "start " + rel.sha_hex))
        return journal_failed();
    wait_line("Writing funeOS. Keep the cable in.");
    std::string zero(std::min<uint64_t>(kVbmetaZero, vbs), '\0'), misc(kMiscZero, '\0');
    const std::pair<std::string, const std::string*> seq[] = {
        {o.f_part("vbmeta"), &zero}, {o.f_part("dtbo"), &dtd}, {o.f_part("boot"), &bod},
        {o.f_part("system"), &syd},  {o.f_part("vbmeta"), &vbd}, {"misc", &misc},
    };
    for (const auto& w : seq) {
        Step st;
        if (!write(fb, w.first, *w.second, st))
            return st;
    }
    FbReply r = fb.set_active(o.f_slot());
    if (!r.ok())
        return r.status == FbStatus::Fail ? fail("set_active: " + fb_reply_text(r))
                                          : soft_fail("set_active: " + fb_reply_text(r));
    SlotVars f = slot_vars(fb, o.f());
    std::string cs = fb_var(fb, "current-slot", ok);
    if (!f.ok || f.tries != kFactoryTries || f.successful != "no" || f.unbootable != "no" || slot_index(cs) != o.f())
        return fb.tainted() ? soft_fail("the slot reads after set_active: no answer")
                            : fail("the funeOS copy is not active after set_active");
    if (data_kept)
        j_.add("funeos_kept");
    none_line(kAfterWrites);
    fb.reboot();
    j_.add("flash_F", "done " + rel.sha_hex);
    j_.copy();
    soft_ = 0;
    return again();
}

bool Flow::unit_lock(Adb& a, Step& w)
{
    std::string boot = sh_text(a, "cat /proc/sys/kernel/random/boot_id"), holder;
    std::string owner = unit_lock_owner(run_id_, boot.empty() ? "unknown" : boot);
    UnitLock l = unit_lock_take(a, owner, holder);
    if (l == UnitLock::Ours) {
        lock_owner_ = owner;
        if (gate_ == Gate::DevLock)
            gate_ = Gate::None;
        return true;
    }
    if (l == UnitLock::Other)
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
    if (kind_ != "r3" || !j_.has("end_written") || j_.has("locked"))
        return;
    Seen s = look();
    if (s.kind != UnitKind::Funeos)
        return;
    Adb a(usb_, io_.clock, io_.log);
    Step w;
    if (!adb_up(s, a, w, false) || !unit_lock(a, w))
        return;
    sh_ok(a, "rm -f " + run_file("funeos.restore.end"));
    unit_unlock(a);
}

Flow::Step Flow::to_fastboot(Adb& a)
{
    Step w;
    if (!unit_lock(a, w))
        return w;
    std::string out;
    int rc = -1;
    a.run("funeos-abrefill bootloader && reboot", out, rc);
    lock_owner_.clear();
    none_line(kToLoader);
    return again();
}

bool Flow::crash_net(Adb& a, Step& w)
{
    auto starting = [&] {
        waits_.erase("stockcopy");
        waits_.erase("model");
        wait_line("funeOS is starting.");
        w = again(kSlowMs);
        return false;
    };
    auto dead = [&](const std::string& why, const std::string& text) {
        io_.log.line("crash net: " + why);
        w = stop("crash_net", text);
        return false;
    };
    if (flash_done())
        none_line(kAfterWrites);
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
                    "funeOS on the player did not report healthy (funeos.healthy) in 15 minutes.");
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

Flow::Step Flow::recovery_menu(Adb& a, bool fastboot_needed)
{
    if (sh_ok(a, "test -e " + run_file("funeos.writing"))) {
        wait_line(kUpdating);
        return again();
    }
    if (fastboot_needed)
        return to_fastboot(a);
    show(Gate::RecMenu);
    return again();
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
    if (cmdline_value(cmdline, "androidboot.mode") == "charger") {
        show(Gate::Charger);
        return again();
    }
    Orientation f = Orientation::funeos_on(cmdline_value(cmdline, "androidboot.slot_suffix"));
    Orientation o = recorded();
    if (!cmdline_has(cmdline, "skip_initramfs")) {
        std::string conf;
        sh_cat(a, "/etc/funeos/ab.conf", conf);
        if (conf.find("own=stock") != std::string::npos)
            f = Orientation::stock_on(cmdline_value(cmdline, "androidboot.slot_suffix"));
        if (!o.valid() && f.valid())
            j_.add("orientation", f.text());
        return recovery_menu(a, !flash_done() && (kind_ != "reinstall" || j_.has("to_fastboot")));
    }
    if (!f.valid())
        return fail("funeOS reports no slot");
    if (!o.valid()) {
        j_.add("orientation", f.text());
        o = f;
    } else if (f != o) {
        return fail("funeOS runs from the copy recorded as Android's");
    }
    if (j_.get("model").empty()) {
        std::string m = prop_value(sh_text(a, "cat /vendor/build.prop"), "ro.product.vendor.name");
        if (m.empty())
            m = sh_text(a, "cat /data/funeos/model");
        if (!m.empty())
            j_.add("model", m);
    }
    if (kind_ == "reinstall")
        return reinstall(a, o);
    std::string mode = first_line(sh_text(a, "cat " + run_file("funeos.mode")));
    if (!flash_done()) {
        std::string seq = sh_text(a, "cat /etc/funeos/seq");
        if (j_.get("flash_F").rfind("start ", 0) == 0 && seq == std::to_string(io_.release->seq)) {
            j_.add("flash_F", "done " + io_.release->sha_hex);
            return now();
        }
        if (!j_.add("to_fastboot"))
            return journal_failed();
        return to_fastboot(a);
    }
    if (mode == "setup")
        return setup_step(a, o);
    if (mode == "normal") {
        if (!crash_net(a, w))
            return w;
        if (!j_.has("setup") && j_.has("parts"))
            j_.add("setup", "done");
        return finish(a, o);
    }
    wait_line("funeOS is starting.");
    return again();
}

Flow::Step Flow::setup_step(Adb& a, const Orientation& o)
{
    if (!sh_ok(a, "test -e " + run_file("funeos.install"))) {
        Step w;
        if (!unit_lock(a, w))
            return w;
        bool ok = put_text(a, run_file("funeos.install"), {"installer " + run_id_});
        unit_unlock(a);
        if (!ok)
            return soft_fail("the install mark did not write on the player");
    }
    std::string st = first_line(sh_text(a, "cat " + run_file("funeos.setup")));
    if (st.rfind("hold ", 0) == 0) {
        std::string record = st.substr(5);
        if (!j_.has("hold")) {
            std::string cmdline;
            sh_cat(a, "/proc/cmdline", cmdline);
            std::string seq = sh_text(a, "cat /etc/funeos/seq");
            if (cmdline_value(cmdline, "gpt_disk") != "mmcblk2" || cmdline_value(cmdline, "rootfstype") != "squashfs")
                return fail("funeOS starts with another cmdline: " + trimmed(cmdline));
            if (seq.empty() || seq.find_first_not_of("0123456789") != std::string::npos ||
                std::stoull(seq) < kMinSeq)
                return fail("funeOS on the player has seq '" + seq + "'");
            j_.add("hold", record);
        }
        return parts_step(a, o, record == "none" || record == "restored");
    }
    if (st == "offer") {
        show(Gate::Setup);
        return again();
    }
    if (st == "battery") {
        show(Gate::SetupBattery);
        return again();
    }
    if (st == "writing" || st == "formatting" || st == "restoring" || st == "restarting") {
        none_line(kSetupRestarts);
        wait_line(kSetupRestarts);
        return again();
    }
    if (st == "choice" || st.rfind("error", 0) == 0)
        return stop("setup", "The player's setup stopped (" + st + "). Restore Android or run install again.");
    wait_line("funeOS prepares its setup.");
    return again();
}

Flow::Step Flow::parts_step(Adb& a, const Orientation& o, bool live_gpt)
{
    Step w;
    if (!unit_lock(a, w))
        return w;
    w = parts_run(a, o, live_gpt);
    unit_unlock(a);
    return w;
}

Flow::Step Flow::parts_run(Adb& a, const Orientation& o, bool live_gpt)
{
    std::string backup = run_file("funeos.backup");
    std::string ch = j_.get("choices");
    PartSet set = PartSet::All;
    if (!ch.empty())
        part_set_parse(ch.substr(ch.find(' ') + 1), set);
    if (j_.has("parts")) {
        std::string p = head_word(j_.get("parts"));
        std::string want = p == "done" ? "done" : "skip";
        if (first_line(sh_text(a, "cat " + backup)) != want)
            put_backup(a, {want});
        return again();
    }
    if (set == PartSet::None) {
        put_backup(a, {"skip"});
        j_.add("parts", "skip");
        return again();
    }
    auto ended = [&] {
        std::string bk, st;
        return (sh_cat(a, backup, bk) && first_line(bk) == "skip") ||
               (sh_cat(a, run_file("funeos.setup"), st) && first_line(st).rfind("hold ", 0) != 0);
    };
    if (ended()) {
        j_.add("parts", "skipped_on_unit");
        note("The partition backup was skipped on the player.");
        return again();
    }
    std::string gpt;
    bool ok = a.exec(dump_disk_cmd(0, kGptPrimarySectors * kSector),
                     [&](const uint8_t* p, size_t n) {
                         gpt.append((const char*)p, n);
                         return true;
                     },
                     kDumpIdleMs);
    GptTable t;
    std::string why = ok ? gpt_parse(gpt, t) : a.error();
    if (!why.empty())
        return fail("the player's partition table: " + why);
    uint64_t n = 0, b0 = 0, b1 = 0;
    std::string ns = sh_text(a, "cat /sys/block/mmcblk2/size"), s0 = sh_text(a, "cat /sys/block/mmcblk2boot0/size"),
                s1 = sh_text(a, "cat /sys/block/mmcblk2boot1/size");
    if (!fb_number(ns, n) || !fb_number(s0, b0) || !fb_number(s1, b1))
        return fail("the player's disk sizes did not read");
    std::vector<PartItem> items = part_items(t, n, b0 * kSector, b1 * kSector, o, set == PartSet::All, live_gpt);
    PartsInfo info;
    info.disk_sectors = n;
    info.disk_guid = guid_text(t.disk_guid);
    info.model = model();
    info.serial = serial_;
    info.orientation = o.text();
    info.tool = io_.version;
    info.date = utc_text(io_.clock.unix_s());
    progress_at_ = 0;
    uint64_t said = io_.clock.now_ms();
    BackupIo b{a, io_.clock, io_.log, folder_, [&] { return io_.ui.cancelled(); },
               [&](uint64_t done_bytes, uint64_t total) {
                   if (io_.clock.now_ms() - said >= kSayMs) {
                       said = io_.clock.now_ms();
                       note("Backing up partitions: " + gb(done_bytes) + " of " + gb(total) + " GB");
                   }
                   if (progress_at_ && io_.clock.now_ms() - progress_at_ < kProgressMs)
                       return;
                   progress_at_ = io_.clock.now_ms();
                   int pct = total ? (int)(done_bytes * 100 / total) : 100;
                   put_backup(a, {"copying", std::to_string(pct) + "%"});
               }};
    wait_line("Backing up the player's partitions.");
    PartsResult r = backup_parts(b, items, info, ended);
    if (r.end == PartsEnd::Stopped)
        return cancelled();
    if (r.end == PartsEnd::Skipped) {
        j_.add("parts", "skipped_on_unit");
        note("The partition backup was skipped on the player.");
        return again();
    }
    if (r.end == PartsEnd::Failed)
        return fail("partition backup: " + r.why);
    j_.add("parts", "done " + r.manifest_sha);
    put_backup(a, {"done"});
    j_.copy();
    return again();
}

bool Flow::pull_gpt(Adb& a)
{
    const char* const names[] = {"gpt-primary-34.img", "gpt-backup-33.img", "record.img"};
    std::string data[3];
    if (!a.sync_start())
        return false;
    bool ok = true;
    for (int i = 0; i < 3; i++)
        ok = ok && a.recv(std::string(kSetupDir) + "/" + names[i], [&](const uint8_t* p, size_t n) {
            data[i].append((const char*)p, n);
            return true;
        });
    a.sync_end();
    auto original = [](const std::string& primary) {
        GptTable t;
        return gpt_parse(primary, t).empty() && t.find("userdata") && !t.find("funeos");
    };
    if (!ok || !original(data[0]) || data[1].size() != kGptBackupSectors * kSector)
        return false;
    for (const std::string& dir : {path_join(unit_dir(io_.data, serial_), "gpt"), path_join(folder_, "gpt")}) {
        std::string have;
        if (read_file(path_join(dir, names[0]), have) && original(have))
            continue;
        if (!make_dirs(dir))
            return false;
        for (int i = 0; i < 3; i++)
            if (!write_file(path_join(dir, names[i]), data[i]))
                return false;
    }
    return true;
}

std::string Flow::push_upt(Adb& a, Step& w)
{
    std::string mounts;
    sh_cat(a, "/proc/mounts", mounts);
    bool rw = false;
    for (const std::string& l : lines_of(mounts)) {
        size_t p1 = l.find(' '), p2 = p1 == std::string::npos ? p1 : l.find(' ', p1 + 1);
        size_t p3 = p2 == std::string::npos ? p2 : l.find(' ', p2 + 1);
        if (p3 != std::string::npos && l.substr(p1 + 1, p2 - p1 - 1) == kCard && l.compare(p3 + 1, 3, "rw,") == 0)
            rw = true;
    }
    std::string busy;
    for (const char* m : {"fatck", "fatfix", "mkfs", "sdrel"})
        busy += sh_text(a, "test -e " + run_file(std::string("funeos.") + m) + " && echo " + m + "; true");
    if (!rw || !busy.empty()) {
        show(Gate::Card);
        w = again(kSlowMs);
        return "card";
    }
    const Release& rel = *io_.release;
    std::string sig_sha = sha256_file(rel.sig);
    for (const char* dir : {kCard, kUpdateDir}) {
        if (!sh_ok(a, std::string("mkdir -p ") + dir))
            return std::string("cannot make ") + dir;
        for (int i = 0; i < 2; i++) {
            std::string src = i ? rel.sig : rel.upt, name = i ? kUptSigFile : kUptFile;
            std::string to = std::string(dir) + "/" + name, sum = i ? sig_sha : rel.sha_hex;
            FILE* f = open_file(src, "rb");
            if (!f)
                return "cannot read " + src;
            bool sent = a.sync_start() && a.send(to + ".part", 0644, (uint32_t)io_.clock.unix_s(), [&](std::string& c) {
                c.resize(1 << 20);
                size_t n = fread(&c[0], 1, c.size(), f);
                c.resize(n);
                return !ferror(f);
            });
            fclose(f);
            a.sync_end();
            if (!sent)
                return to + ": " + a.error();
            if (head_word(sh_text(a, "sha256sum " + to + ".part")) != sum)
                return to + ".part does not read back";
            if (sh_text(a, "mv " + to + ".part " + to + " && sync && echo moved") != "moved")
                return to + " not renamed";
        }
    }
    return "";
}

std::string Flow::readback(Adb& a, const Orientation& o, bool& lost)
{
    lost = false;
    const Release& rel = *io_.release;
    const StockModel* m = rows();
    if (!m)
        return "stock rows";
    struct Want {
        std::string part;
        const UptEntry* e;
    } wants[] = {{o.f_part("vbmeta"), rel.entry("vbmeta")},
                 {o.f_part("dtbo"), rel.dtbo_for(model())},
                 {o.f_part("boot"), rel.entry("boot")},
                 {o.f_part("system"), rel.entry("system")}};
    for (const Want& w : wants) {
        std::string data, got;
        if (!w.e || !entry_bytes(rel, *w.e, data))
            return w.part + " (a105.upt)";
        if (!unit_md5(a, w.part, w.e->size, got, kMd5BigMs)) {
            lost = true;
            return w.part;
        }
        if (got != md5_of(data))
            return w.part;
    }
    std::string v, m4;
    if (!unit_md5(a, o.f_part("vendor"), kVendorBytes, v, kMd5BigMs) ||
        !unit_md5(a, o.f_part("m4_os"), kM4osBytes, m4, kAdbMsgMs)) {
        lost = true;
        return o.f_part("vendor");
    }
    if (v != m->vendor.md5)
        return o.f_part("vendor");
    return m4 != m->m4_os.md5 ? o.f_part("m4_os") : "";
}

Flow::Step Flow::finish(Adb& a, const Orientation& o)
{
    if (!usb_noted_) {
        note(kUsbCancel);
        usb_noted_ = true;
    }
    std::string sc;
    sh_cat(a, run_file("funeos.stockcopy"), sc);
    bool vendor = false, m4 = false, mounted = false;
    std::string refused;
    for (const std::string& l : lines_of(sc)) {
        std::string t = trimmed(l);
        if (t.rfind("stockcopy ", 0) != 0)
            continue;
        std::string rest = t.substr(10), what = head_word(rest), how = rest.substr(what.size());
        how = trimmed(how);
        bool good = how == "ok" || how == "copied";
        if (what == "vendor")
            vendor = good;
        if (what == "m4_os")
            m4 = good;
        if (how == "refused mounted")
            mounted = true;
        else if (!good)
            refused = what + " " + how;
    }
    if (mounted) {
        if (j_.later("stockcopy_reboot", "run"))
            return fail("the stock copy stays refused while vendor is mounted");
        Step w;
        if (!unit_lock(a, w))
            return w;
        j_.add("stockcopy_reboot");
        none_line(kAfterWrites);
        sh_ok(a, "reboot");
        lock_owner_.clear();
        return again();
    }
    if (!refused.empty())
        return stop("stockcopy", "funeOS could not copy Android's vendor parts (" + refused + ").");
    if (!vendor || !m4) {
        if (waited("stockcopy", kFileWaitMs))
            return stop("stockcopy_wait", "funeOS on the player did not report its copy of Android's vendor parts "
                                          "(funeos.stockcopy) in 10 minutes.");
        wait_line("funeOS copies Android's vendor parts to its own copy.");
        return again(kSlowMs);
    }
    if (!j_.has("gpt_pulled")) {
        if (!pull_gpt(a))
            return soft_fail("the original partition table did not copy to this computer");
        j_.add("gpt_pulled");
    }
    std::string ch = j_.get("choices");
    PartSet set = PartSet::All;
    if (!ch.empty())
        part_set_parse(ch.substr(ch.find(' ') + 1), set);
    if (!j_.has("parts") && set != PartSet::None) {
        if (file_exists(path_join(folder_, "parts.txt")))
            j_.add("parts", "kept");
        else
            return parts_step(a, o, false);
    }
    std::string mf;
    if (!sh_cat(a, "/data/funeos/model", mf)) {
        if (waited("model", kFileWaitMs))
            return stop("model_file", "funeOS on the player did not write /data/funeos/model in 10 minutes.");
        wait_line("funeOS writes its model file.");
        return again(kSlowMs);
    }
    if (!j_.has("upt")) {
        Step w;
        if (!unit_lock(a, w))
            return w;
        std::string why = push_upt(a, w);
        unit_unlock(a);
        if (why == "card")
            return w;
        if (!why.empty())
            return soft_fail("a105.upt to the player: " + why);
        j_.add("upt", "pushed");
    }
    if (gate_ == Gate::Card)
        gate_ = Gate::None;
    if (!j_.has("readback")) {
        wait_line("Checking what was written.");
        bool lost = false;
        std::string bad = readback(a, o, lost);
        if (lost)
            return soft_fail("the read back of " + bad + " did not answer");
        if (!bad.empty())
            return stop("readback", "The player's " + bad + " does not read back as written. Run install again.");
        j_.add("readback", "ok");
    }
    if (!sh_ok(a, "test -e " + run_file("funeos.healthy"))) {
        wait_line("funeOS is starting.");
        return again(kSlowMs);
    }
    std::string h1 = sh_text(a, "cat " + run_file("funeos.hb"));
    io_.clock.sleep_ms(kHbGapMs);
    std::string h2 = sh_text(a, "cat " + run_file("funeos.hb"));
    if (h1 == h2)
        return again();
    std::string mark, ud = j_.get("usb_debug"), script = run_file("funeos.usbdebug.sh"),
                      log = run_file("funeos.usbdebug.log");
    if (!sh_cat(a, "/etc/funeos/testkey", mark) || (trimmed(mark) != "0" && trimmed(mark) != "1")) {
        if (waited("testkey", kFileWaitMs))
            return stop("testkey", "funeOS on the player did not read its image marker (/etc/funeos/testkey) in 10 "
                                   "minutes, so USB debugging was left as it is. Run install again.");
        wait_line("Reading the player's image marker.");
        return again(kSlowMs);
    }
    noadb_at_ = 0;
    if (trimmed(mark) == "0" && ud.empty()) {
        Step w;
        if (!unit_lock(a, w))
            return w;
        bool ok = put_text(a, script, usb_off_lines()) &&
                  sh_ok(a, "nohup setsid sh " + script + " > " + log + " 2>&1 < /dev/null &");
        unit_unlock(a);
        if (!ok)
            return soft_fail("the usb debugging script did not start on the player");
        j_.add("usb_debug", "asked " + unix_text());
        wait_line(kUsbOffWait);
        return again(kSlowMs);
    }
    if (ud.rfind("asked", 0) == 0) {
        std::string out;
        sh_cat(a, log, out);
        if (out.find("usbdebug: failed") != std::string::npos)
            return stop("usb_debug", "USB debugging did not turn off on the player (" + trimmed(out) +
                                         "), it stays on: Settings > connect > usb debugging.");
        if (waited("usb_debug", kFileWaitMs))
            return stop("usb_debug_wait", "The player still answers adb 10 minutes after USB debugging was turned off.");
        wait_line(kUsbOffWait);
        return again(kSlowMs);
    }
    j_.add("done", unix_text());
    j_.add("kept", "done " + o.text() + " " + unix_text());
    return done("done");
}

Flow::Step Flow::reinstall(Adb& a, const Orientation& o)
{
    std::string mode = first_line(sh_text(a, "cat " + run_file("funeos.mode")));
    if (mode != "normal") {
        wait_line("funeOS is starting.");
        return again();
    }
    if (!j_.has("again") || flash_done()) {
        Step w;
        if (!crash_net(a, w))
            return w;
        if (!hb_moved_) {
            wait_line("funeOS is starting.");
            return again(kHbGapMs);
        }
    }
    if (flash_done())
        return finish(a, o);
    const StockModel* m = rows();
    if (!model_known(model()))
        return stop("model", model_note(model()));
    if (!m || m->relock.empty())
        return stop("rows", "This installer has no stock rows for " + model() + ".");
    if (!j_.has("stock_checked")) {
        wait_line("Checking Android's copy.");
        StockCheck c = check_stock_slot(a, *m, o, false);
        if (!c.read_ok)
            return fail("Android's copy did not read");
        if (c.source_ok)
            j_.add("stock_verified");
        if (!c.mismatch.empty()) {
            note(kNoLockedRestore);
            j_.add("relock_rows", "differ " + c.mismatch);
        }
        j_.add("stock_checked");
    }
    std::string show_text = sh_text(a, "funeos-abrefill show");
    int tries = -1;
    for (const std::string& l : lines_of(show_text)) {
        if (l.rfind("slot ", 0) != 0 || l.find(" own ") == std::string::npos)
            continue;
        size_t at = l.find(" tries ");
        if (at != std::string::npos)
            tries = std::stoi(l.substr(at + 7));
    }
    if (tries < kTriesMin)
        return stop("tries", "funeOS has too few boot tries left. Restart funeOS, then run install again.");
    std::string seq = sh_text(a, "cat /etc/funeos/seq");
    uint64_t unit_seq = 0;
    if (!fb_number(seq, unit_seq))
        return fail("funeOS seq reads '" + seq + "'");
    std::string older = release_seq_check(*io_.release, (uint32_t)unit_seq);
    if (!older.empty())
        return stop("older", older);
    if (!j_.has("choices"))
        j_.add("choices", "off all");
    if (!j_.has("parts") && !file_exists(path_join(folder_, "parts.txt"))) {
        if (!j_.has("gpt_pulled")) {
            if (!pull_gpt(a))
                return soft_fail("the original partition table did not copy to this computer");
            j_.add("gpt_pulled");
        }
        return parts_step(a, o, false);
    }
    if (!j_.has("parts"))
        j_.add("parts", "kept");
    if (!j_.add("to_fastboot"))
        return journal_failed();
    return to_fastboot(a);
}

}
