#include "unit.h"

#include <sstream>

#include "adb.h"
#include "fastboot.h"
#include "journal.h"
#include "lock.h"
#include "os.h"
#include "slots.h"

namespace fd::inst {

namespace {

constexpr uint64_t kStatusConnectMs = 5000;

std::string trim(std::string s)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' '))
        s.pop_back();
    return s;
}

std::string lower(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return s;
}

constexpr const char* kBusyText = "Another program uses the player's connection (often adb or fastboot). Close it.";

std::string open_state(UsbError e)
{
#ifdef _WIN32
    if (e == UsbError::Access)
        return "busy";
#endif
    return e == UsbError::Busy ? "busy" : e == UsbError::Access ? "noperm" : "error";
}

void open_failed(UnitStatus& st, const char* what, UsbError e)
{
    st.state = open_state(e);
    st.notes.push_back(st.state == "busy" ? std::string(kBusyText) : std::string(what) + " open: " + usb_error_name(e));
}

std::string busy_unlock_serial(const std::string& data)
{
    if (data.empty())
        return "";
    for (const std::string& serial : list_dir(path_join(data, "units"))) {
        std::string path = path_join(unit_dir(data, serial), kJournalFile), why;
        Journal j;
        if (file_exists(path) && j.open(path, why) && journal_unlock_running(j))
            return serial;
    }
    return "";
}

std::string shell(Adb& adb, const std::string& cmd, bool* ok = nullptr)
{
    std::string out;
    int rc = -1;
    bool done = adb.run(cmd, out, rc) && rc == 0;
    if (ok)
        *ok = done;
    return done ? trim(out) : "";
}

void journal_orientation(StatusIo& io, UnitStatus& st)
{
    if (st.serial.empty() || io.data.empty())
        return;
    std::string path = path_join(unit_dir(io.data, st.serial), kJournalFile);
    if (!file_exists(path))
        return;
    Journal j;
    std::string why;
    if (!j.open(path, why)) {
        st.notes.push_back("journal: " + why);
        return;
    }
    Orientation o = Orientation::parse(j.kept("orientation"));
    if (st.orientation.empty() && o.valid())
        st.orientation = o.text() + " (journal)";
    else if (o.valid() && st.orientation != o.text())
        st.notes.push_back("the journal records " + o.text());
    if (j.flow_open())
        st.notes.push_back("an open " + j.flow() + " flow in " + path);
}

void stock_orientation(StatusIo& io, UnitStatus& st, const std::string& slot)
{
    std::string note = model_note(st.model);
    if (!note.empty())
        st.notes.push_back(note);
    if (!model_known(st.model))
        return;
    const StockModel* m = io.stock.find(st.model);
    if (!m) {
        st.notes.push_back("stock.txt has no rows for " + st.model);
        return;
    }
    if (m->version.empty()) {
        st.notes.push_back("stock.txt has no version row for " + st.model);
        return;
    }
    if (!version_ok(st.version)) {
        st.notes.push_back("Android version " + (st.version.empty() ? std::string("not read") : st.version));
        return;
    }
    int c = version_cmp(st.version, m->version);
    if (c < 0) {
        st.notes.push_back("Update the player to " + m->version + " with Sony's updater first, then run this again.");
        return;
    }
    if (c > 0) {
        st.notes.push_back("This Android version is not supported yet.");
        return;
    }
    Orientation o = Orientation::stock_on(slot);
    if (o.valid())
        st.orientation = o.text();
    else
        st.notes.push_back("Android runs from slot " + (slot.empty() ? std::string("?") : slot));
}

void stock_status(StatusIo& io, const UsbDevice& d, UnitStatus& st)
{
    Adb adb(io.usb, io.clock, io.log);
    UsbError e = adb.open(d);
    if (e != UsbError::Ok) {
        open_failed(st, "adb", e);
        return;
    }
    AdbState s = adb.connect(io.key, kStatusConnectMs);
    if (s == AdbState::NeedAllow)
        s = adb.wait_allow(kStatusAllowMs);
    if (s != AdbState::Connected) {
        adb.close();
        if (s == AdbState::NeedAllow && io.key) {
            std::string fp = io.key->fingerprint();
            st.state = "stock-unauth";
            st.fingerprint = fp;
            st.notes.push_back("Unlock the player's screen. In \"Allow USB debugging?\", tick Always allow from this "
                               "computer, then OK. The key ends in " +
                               fp.substr(fp.size() > 8 ? fp.size() - 8 : 0) + ".");
            return;
        }
        st.state = "error";
        st.notes.push_back("adb: " + adb.error());
        return;
    }
    st.state = "stock-adb";
    st.mode = "stock Android";
    st.model = shell(adb, "getprop ro.product.vendor.name");
    st.version = shell(adb, "getprop ro.build.display.id");
    std::string slot = shell(adb, "getprop ro.boot.slot_suffix");
    std::string locked = shell(adb, "getprop ro.boot.flash.locked");
    std::string serial = shell(adb, "getprop ro.serialno");
    adb.close();
    if (!serial.empty())
        st.serial = serial;
    st.bootloader = locked == "1" ? "locked" : locked == "0" ? "unlocked" : "unknown";
    stock_orientation(io, st, slot);
    journal_orientation(io, st);
}

void fastboot_status(StatusIo& io, const UsbDevice& d, UnitStatus& st)
{
    Journal j;
    std::string why, path = path_join(unit_dir(io.data, st.serial), kJournalFile);
    bool busy = false;
    if (st.serial.empty()) {
        st.serial = busy_unlock_serial(io.data);
        busy = !st.serial.empty();
    } else {
        busy = !io.data.empty() && file_exists(path) && j.open(path, why) && journal_unlock_running(j);
    }
    if (busy) {
        st.state = "fastboot-busy-unlock";
        st.mode = "fastboot, unlock running";
        journal_orientation(io, st);
        return;
    }
    Fastboot fb(io.usb, io.clock, io.log);
    UsbError e = fb.open(d, false);
    if (e != UsbError::Ok) {
        open_failed(st, "fastboot", e);
        return;
    }
    st.mode = "fastboot";
    FbReply r = fb.getvar("serialno");
    if (r.ok() && !r.text.empty())
        st.serial = r.text;
    r = fb.getvar("unlocked");
    st.bootloader = !r.ok() ? "unknown" : r.text == "yes" ? "unlocked" : r.text == "no" ? "locked" : r.text;
    st.state = st.bootloader == "locked" ? "fastboot-locked" : st.bootloader == "unlocked" ? "fastboot-unlocked" : "fastboot";
    r = fb.getvar("current-slot");
    if (r.ok())
        st.notes.push_back("current slot " + r.text);
    for (int i = 0; i < 2; i++) {
        std::string l = slot_letter(i);
        FbReply ok = fb.getvar("slot-successful:" + l), tries = fb.getvar("slot-retry-count:" + l),
                bad = fb.getvar("slot-unbootable:" + l);
        st.notes.push_back("slot " + l + ": successful " + (ok.ok() ? ok.text : "?") + ", tries " +
                           (tries.ok() ? tries.text : "?") + ", unbootable " + (bad.ok() ? bad.text : "?"));
    }
    fb.close();
    journal_orientation(io, st);
    if (st.orientation.empty())
        st.notes.push_back("the orientation is read from Android or funeOS");
}

void funeos_status(StatusIo& io, const UsbDevice& d, UnitStatus& st)
{
    Adb adb(io.usb, io.clock, io.log);
    UsbError e = adb.open(d);
    if (e != UsbError::Ok) {
        open_failed(st, "adb", e);
        return;
    }
    if (adb.connect(io.key, kStatusConnectMs) != AdbState::Connected) {
        adb.close();
        st.state = "error";
        st.notes.push_back("adb: " + adb.error());
        return;
    }
    std::string cmdline = shell(adb, "cat /proc/cmdline");
    std::string serial = cmdline_value(cmdline, "androidboot.serialno");
    if (!serial.empty())
        st.serial = serial;
    Orientation o = Orientation::funeos_on(cmdline_value(cmdline, "androidboot.slot_suffix"));
    if (o.valid())
        st.orientation = o.text();
    else
        st.notes.push_back("no slot on the funeOS cmdline");
    if (cmdline_value(cmdline, "androidboot.mode") == "charger") {
        st.state = "funeos-charger";
        st.mode = "funeOS charger";
    } else if (!cmdline_has(cmdline, "skip_initramfs")) {
        st.state = "funeos-recovery";
        st.mode = "funeOS recovery menu";
    } else {
        std::string mode = shell(adb, "cat /tmp/funeos/funeos.mode");
        st.mode = "funeOS " + (mode.empty() ? std::string("starting") : mode);
        st.state = mode == "normal" ? "funeos-normal" : mode.empty() ? "funeos-starting" : "funeos-setup";
    }
    st.model = prop_value(shell(adb, "cat /vendor/build.prop"), "ro.product.vendor.name");
    if (st.model.empty())
        st.model = shell(adb, "cat /data/funeos/model");
    std::string seq = shell(adb, "cat /etc/funeos/seq");
    st.version = seq.empty() ? "" : "funeOS seq " + seq;
    std::string holder = unit_lock_holder(adb);
    st.devlock = holder.empty() ? "free" : holder;
    adb.close();
    std::string note = model_note(st.model);
    if (!st.model.empty() && !note.empty())
        st.notes.push_back(note);
    journal_orientation(io, st);
}

}

const char* unit_kind_name(UnitKind k)
{
    switch (k) {
    case UnitKind::None:
        return "none";
    case UnitKind::StockMtp:
        return "stock-mtp";
    case UnitKind::StockAdb:
        return "stock-adb";
    case UnitKind::StockRecovery:
        return "stock-recovery";
    case UnitKind::Fastboot:
        return "fastboot";
    case UnitKind::Funeos:
        return "funeos";
    }
    return "none";
}

UnitKind unit_kind(const UsbDevice& d)
{
    bool adb = d.iface(0xff, 0x42, 0x01) != nullptr;
    if (d.vid == kSonyVid)
        return adb ? UnitKind::StockAdb : UnitKind::StockMtp;
    if (d.vid == kGoogleVid && d.pid == kRecoveryPid)
        return UnitKind::StockRecovery;
    if (d.vid == kUbootVid && d.pid == kUbootPid && d.iface(0xff, 0x42, 0x03))
        return UnitKind::Fastboot;
    bool named = d.serial.empty() || d.serial.rfind("fune_a105_", 0) == 0 || d.serial.rfind("funeos_a105_", 0) == 0;
    if (d.vid == kGoogleVid && (d.pid == kFuneosPid || d.pid == kFuneosMtpPid) && adb && named)
        return UnitKind::Funeos;
    return UnitKind::None;
}

std::string udev_command()
{
    const char* ids[] = {"ATTR{idVendor}==\"054c\", ENV{ID_USB_INTERFACES}==\"*:ff4201:*\"",
                         "ATTR{idVendor}==\"0525\", ATTR{idProduct}==\"a4a5\"",
                         "ATTR{idVendor}==\"18d1\", ATTR{idProduct}==\"4ee7\"",
                         "ATTR{idVendor}==\"18d1\", ATTR{idProduct}==\"d002\"",
                         "ATTR{idVendor}==\"18d1\", ATTR{idProduct}==\"4ee2\""};
    std::string c = "printf '%s\\n'";
    for (const char* i : ids)
        c += std::string(" 'SUBSYSTEM==\"usb\", ") + i + ", TAG+=\"uaccess\"'";
    return c + " | sudo tee /etc/udev/rules.d/70-funeos-a105.rules > /dev/null && sudo udevadm control --reload && " +
           "sudo udevadm trigger";
}

std::string unit_tail(const UsbDevice& d)
{
    return lower(d.serial.size() >= 4 ? d.serial.substr(d.serial.size() - 4) : d.serial);
}

std::string cmdline_value(const std::string& cmdline, const std::string& key)
{
    std::istringstream in(cmdline);
    std::string w, v;
    while (in >> w)
        if (w.size() > key.size() && w.compare(0, key.size(), key) == 0 && w[key.size()] == '=')
            v = w.substr(key.size() + 1);
    return v;
}

bool cmdline_has(const std::string& cmdline, const std::string& word)
{
    std::istringstream in(cmdline);
    std::string w;
    while (in >> w)
        if (w == word)
            return true;
    return false;
}

std::string prop_value(const std::string& text, const std::string& key)
{
    std::istringstream in(text);
    std::string line, v;
    while (std::getline(in, line))
        if (line.size() > key.size() && line.compare(0, key.size(), key) == 0 && line[key.size()] == '=')
            v = trim(line.substr(key.size() + 1));
    return v;
}

UnitStatus unit_status(StatusIo& io)
{
    UnitStatus st;
    std::vector<UsbDevice> units;
    for (const UsbDevice& d : io.usb.list())
        if (unit_kind(d) != UnitKind::None)
            units.push_back(d);
    if (units.empty()) {
        st.state = "none";
        st.notes.push_back("Connect the player to this computer with a USB data cable and turn it on.");
        return st;
    }
    for (const UsbDevice& d : units)
        if (unit_tail(d) != unit_tail(units[0]) || (units.size() > 1 && unit_tail(d).empty())) {
            st.state = "two-units";
            st.notes.push_back("More than one player is connected. Disconnect the others.");
            return st;
        }
    const UsbDevice& d = units[0];
    UnitKind k = unit_kind(d);
    st.usb_serial = d.serial;
    st.serial = k == UnitKind::Funeos ? "" : d.serial;
    if (d.access == UsbError::Access) {
#ifdef _WIN32
        st.state = "busy";
        st.notes.push_back(kBusyText);
#else
        st.state = "noperm";
        st.notes.push_back("Linux does not let this program open the player. Run once: " + udev_command() +
                           ", then reconnect the player.");
#endif
        return st;
    }
    if (d.access == UsbError::NoDriver && k != UnitKind::StockMtp && k != UnitKind::StockRecovery) {
        st.state = k == UnitKind::StockAdb   ? "stock-nodriver"
                   : k == UnitKind::Fastboot ? "fastboot-nodriver"
                                             : "funeos-nodriver";
        st.notes.push_back("Windows needs a driver for the player's debug connection.");
        return st;
    }
    switch (k) {
    case UnitKind::StockMtp:
        st.state = "stock-mtp";
        st.mode = "stock Android, USB debugging off";
        st.notes.push_back("On the player: 1. Settings > About, tap Build number 7 times. 2. Developer options: turn on "
                           "OEM unlocking and confirm (enter the screen lock PIN if asked). 3. Developer options: turn "
                           "on USB debugging and confirm.");
        break;
    case UnitKind::StockRecovery:
        st.state = "stock-recovery";
        st.mode = "stock recovery";
        break;
    case UnitKind::StockAdb:
        stock_status(io, d, st);
        break;
    case UnitKind::Fastboot:
        fastboot_status(io, d, st);
        break;
    case UnitKind::Funeos:
        funeos_status(io, d, st);
        break;
    case UnitKind::None:
        break;
    }
    return st;
}

std::string status_text(const UnitStatus& s)
{
    std::string t = "state: " + s.state + "\n";
    auto add = [&](const char* k, const std::string& v) {
        if (!v.empty())
            t += std::string(k) + ": " + v + "\n";
    };
    add("serial", s.serial);
    if (s.usb_serial != s.serial)
        add("usb serial", s.usb_serial);
    add("mode", s.mode);
    add("model", s.model);
    add("version", s.version);
    add("orientation", s.orientation);
    add("bootloader", s.bootloader);
    add("unit lock", s.devlock);
    add("adb key", s.fingerprint);
    for (const std::string& n : s.notes)
        t += "  " + n + "\n";
    return t;
}

}
