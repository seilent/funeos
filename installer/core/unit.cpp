#include "unit.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <iterator>
#include <sstream>

#include "../../player/lib/instwords.h"
#include "adb.h"
#include "fastboot.h"
#include "gates.h"
#include "journal.h"
#include "lock.h"
#include "ops.h"
#include "os.h"
#include "release.h"
#include "slots.h"

namespace fd::inst {

namespace {

constexpr uint64_t kStatusConnectMs = 5000;
constexpr char kSlotPlayer[] = "/funeos/player/funeos";

std::string trim(std::string s)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' '))
        s.pop_back();
    return s;
}

uint8_t crc7(const uint8_t* p, size_t n)
{
    uint8_t c = 0;
    for (size_t i = 0; i < n; i++)
        for (int b = 7; b >= 0; b--) {
            bool fb = (((p[i] >> b) ^ (c >> 6)) & 1) != 0;
            c = (uint8_t)((c << 1) & 0x7f);
            if (fb)
                c ^= 0x09;
        }
    return c;
}

bool recovery_named(const UsbDevice& d)
{
    bool strings = (d.manufacturer.empty() || d.manufacturer == "Sony") &&
                   (d.product.empty() || d.product == "NW-A100Series");
    bool read = !d.manufacturer.empty() || !d.product.empty();
    bool shut = d.access != UsbError::Ok && d.access != UsbError::NoDevice;
    return (d.serial.empty() || serial_form(d.serial)) && strings && (read || shut);
}

bool nothing_read(const UsbDevice& d)
{
    return d.serial.empty() && d.serial_named && d.manufacturer.empty() && d.product.empty();
}

bool funeos_pid(uint16_t pid) { return pid == kFuneosPid || pid == kFuneosMtpPid || pid == kFuneosWebPid; }

bool a105_ids(const UsbDevice& d)
{
    if (d.vid == kSonyVid)
        return stock_pid(d.pid);
    return d.vid == kGoogleVid && funeos_pid(d.pid) && d.bcd == kA105Bcd;
}

bool a30_sony_pid(uint16_t pid)
{
    return std::find(std::begin(kA30SonyPids), std::end(kA30SonyPids), pid) != std::end(kA30SonyPids);
}

bool a30_ids(const UsbDevice& d)
{
    bool sony = d.vid == kSonyVid &&
                (a30_sony_pid(d.pid) || (kA40Ships && d.pid == kA40SonyPid) || d.pid == kA50SonyPid);
    bool funeos = d.vid == kGoogleVid && funeos_pid(d.pid) &&
                  (d.bcd == kA30Bcd || (kA40Ships && d.bcd == kA40Bcd) || d.bcd == kA50Bcd);
    return sony || funeos || (d.vid == kMtkVid && d.pid == kMtkPid);
}

template <size_t N> bool listed(const uint16_t (&ids)[N], uint16_t pid)
{
    return std::find(ids, ids + N, pid) != ids + N;
}

bool rock_loader(UnitKind k) { return k == UnitKind::DX160Loader || k == UnitKind::DX160Maskrom; }

bool m500_shared(UnitKind k) { return k == UnitKind::M500Android || k == UnitKind::M500Fastboot; }

bool known_serial(const UsbDevice& d, const std::string& data, const std::string& bound, std::string& why)
{
    if (d.serial.empty())
        return false;
    if (lower(d.serial) == lower(bound))
        return true;
    if (data.empty() || !serial_form(d.serial))
        return false;
    std::vector<std::string> units;
    if (!unit_serials(data, units, &why))
        return false;
    for (const std::string& s : units)
        if (s == d.serial)
            return true;
    return false;
}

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
    st.notes.push_back(st.state == "busy" ? gate_text(Gate::Busy) : std::string(what) + " open: " + usb_error_name(e));
}

std::string busy_loader_serial(const std::string& data, bool lock, std::string& unread)
{
    if (data.empty())
        return "";
    std::vector<std::string> units;
    if (!unit_serials(data, units, &unread))
        return "";
    for (const std::string& serial : units) {
        std::string path = path_join(unit_dir(data, serial), kJournalFile), why;
        Journal j;
        if (serial_form(serial) && file_exists(path) &&
            (!j.open(path, why) || journal_unlock_running(j) || (lock && journal_lock_running(j))))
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
    if (st.serial.empty() || io.data.empty() || !unit_key_ok(st.serial))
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
    if (c != 0 && !m->has(st.version))
        st.notes.push_back(fill(kVersionNote, {m->version, st.version}));
    Orientation o = Orientation::stock_on(slot);
    if (o.valid())
        st.orientation = o.text();
    else
        st.notes.push_back("Android runs from slot " + (slot.empty() ? std::string("?") : slot));
}

bool status_adb(StatusIo& io, const UsbDevice& d, UnitStatus& st, Adb& adb, const char* unauth)
{
    UsbError e = adb.open(d);
    if (e != UsbError::Ok) {
        open_failed(st, "adb", e);
        return false;
    }
    AdbState s = adb.connect(io.key, kStatusConnectMs);
    if (s == AdbState::NeedAllow)
        s = adb.wait_allow(kStatusAllowMs);
    if (s == AdbState::Connected)
        return true;
    adb.close();
    if (s == AdbState::NeedAllow && io.key) {
        std::string fp = io.key->fingerprint();
        st.state = unauth;
        st.fingerprint = fp;
        st.notes.push_back(gate_text(Gate::Allow, {fp.substr(fp.size() > 8 ? fp.size() - 8 : 0)}));
        return false;
    }
    st.state = "error";
    st.notes.push_back("adb: " + adb.error());
    return false;
}

void dx160_status(StatusIo& io, const UsbDevice& d, UnitStatus& st)
{
    Adb adb(io.usb, io.clock, io.log);
    if (!status_adb(io, d, st, adb, "dx160-unauth"))
        return;
    st.state = "dx160-android";
    st.mode = "stock Android";
    st.model = shell(adb, "getprop ro.product.model");
    st.version = shell(adb, "getprop ro.product.firmware");
    adb.close();
}

void stock_status(StatusIo& io, const UsbDevice& d, UnitStatus& st)
{
    Adb adb(io.usb, io.clock, io.log);
    if (!status_adb(io, d, st, adb, "stock-unauth"))
        return;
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
    std::string why;
    if (st.serial.empty())
        st.serial = busy_loader_serial(io.data, true, why);
    if (!why.empty()) {
        st.state = "error";
        st.notes.push_back(why + " The loader is not probed.");
        return;
    }
    bool known = !io.data.empty() && unit_key_ok(st.serial);
    std::string path = known ? path_join(unit_dir(io.data, st.serial), kJournalFile) : "";
    known = known && file_exists(path);
    bool read = known && j.open(path, why);
    if (known && !read) {
        st.state = "fastboot";
        st.mode = "fastboot";
        st.notes.push_back("journal: " + why + "; the loader is not probed");
        return;
    }
    bool unlocking = read && journal_unlock_running(j), locking = read && !unlocking && journal_lock_running(j);
    if (unlocking || locking) {
        st.state = unlocking ? "fastboot-busy-unlock" : "fastboot-busy-lock";
        st.mode = unlocking ? "fastboot, unlock running" : "fastboot, lock running";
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
    FbProbe p = fb.probe();
    if (p == FbProbe::Other) {
        fb.close();
        st.state = "fastboot";
        st.notes.push_back("the loader gave no serial");
        return;
    }
    if (p != FbProbe::Ours) {
        fb.close();
        st.state = "fastboot-silent";
        if (d.serial.empty())
            st.notes.push_back("the loader gave no serial");
        st.notes.push_back("The player's loader does not answer. The loader may be writing: wait a few minutes, then "
                           "run status again. If it still does not answer: " +
                           gate_text(Gate::PowerOff));
        std::string w = read ? j.get("fb_write") : "";
        if (w.rfind("start ", 0) == 0)
            st.notes.push_back("the journal shows a write to " + w.substr(6, w.find(' ', 6) - 6) + " with no answer");
        journal_orientation(io, st);
        return;
    }
    if (d.serial.empty())
        st.serial = fb.serial();
    FbReply r = d.serial.empty() ? FbReply() : fb.getvar("serialno");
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

uint32_t seq_of(const std::string& s)
{
    if (s.empty() || s.size() > 10 || s.find_first_not_of("0123456789") != std::string::npos)
        return 0;
    uint64_t v = std::stoull(s);
    return v <= UINT32_MAX ? (uint32_t)v : 0;
}

void fune_status(StatusIo& io, const UsbDevice& d, UnitStatus& st, const std::string& root)
{
    if (!d.iface(0xff, 0x42, 0x01)) {
        st.notes.push_back(std::string(kNoAdbNote) + ".");
        return;
    }
    Adb adb(io.usb, io.clock, io.log);
    UsbError e = adb.open(d);
    if (e != UsbError::Ok) {
        st.notes.push_back(std::string("adb open: ") + usb_error_name(e));
        return;
    }
    if (adb.connect(nullptr, kStatusConnectMs) == AdbState::Connected)
        st.fune = funeos_read(adb, root);
    else
        st.notes.push_back("adb: " + adb.error());
    adb.close();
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
    std::string install;
    if (!cmdline_has(cmdline, "skip_initramfs"))
        install = shell(adb, std::string("cat /tmp/funeos/") + instwords::kInstallFile);
    if (!install.empty()) {
        st.state = "funeos-recovery-install";
        st.mode = "funeOS recovery, install";
        st.notes.push_back("funeos.install: " + install.substr(0, install.find('\n')));
    } else if (!cmdline_has(cmdline, "skip_initramfs")) {
        st.state = "funeos-recovery";
        st.mode = "funeOS recovery menu";
    } else if (cmdline_value(cmdline, "androidboot.mode") == "charger") {
        st.state = "funeos-charger";
        st.mode = "funeOS charger";
    } else {
        std::string mode = shell(adb, "cat /tmp/funeos/funeos.mode");
        st.mode = "funeOS " + (mode.empty() ? std::string("starting") : mode);
        st.state = mode == "normal" ? "funeos-normal" : mode.empty() ? "funeos-starting" : "funeos-setup";
    }
    if (cmdline_has(cmdline, "skip_initramfs") && cmdline_value(cmdline, "androidboot.mode") != "charger") {
        ModelRead m = model_read(adb);
        st.model = m.model;
        if (!m.answered)
            st.notes.push_back("model unread (adb did not answer)");
        else if (m.ready && m.model.empty())
            st.notes.push_back("model unread (" + m.cause + ")");
    }
    st.fune = funeos_read(adb);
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
    case UnitKind::FuneosNoAdb:
        return "funeos-noadb";
    case UnitKind::A30Sony:
        return "a30-sony";
    case UnitKind::A30Funeos:
        return "a30-funeos";
    case UnitKind::A30Download:
        return "a30-download";
    case UnitKind::A40Sony:
        return "a40-sony";
    case UnitKind::A40Funeos:
        return "a40-funeos";
    case UnitKind::A50Sony:
        return "a50-sony";
    case UnitKind::A50Funeos:
        return "a50-funeos";
    case UnitKind::DX160Android:
        return "dx160-android";
    case UnitKind::DX160Mtp:
        return "dx160-mtp";
    case UnitKind::DX160Funeos:
        return "dx160-funeos";
    case UnitKind::DX160Loader:
        return "dx160-loader";
    case UnitKind::DX160Maskrom:
        return "dx160-maskrom";
    case UnitKind::M500Android:
        return "m500-android";
    case UnitKind::M500Fastboot:
        return "m500-fastboot";
    case UnitKind::M500Init:
        return "m500-init";
    }
    return "none";
}

Board unit_board(UnitKind k)
{
    switch (k) {
    case UnitKind::None:
        return Board::Any;
    case UnitKind::A30Sony:
    case UnitKind::A30Funeos:
    case UnitKind::A30Download:
    case UnitKind::A40Sony:
    case UnitKind::A40Funeos:
    case UnitKind::A50Sony:
    case UnitKind::A50Funeos:
        return Board::A30;
    case UnitKind::DX160Android:
    case UnitKind::DX160Mtp:
    case UnitKind::DX160Funeos:
    case UnitKind::DX160Loader:
    case UnitKind::DX160Maskrom:
        return Board::DX160;
    case UnitKind::M500Android:
    case UnitKind::M500Fastboot:
    case UnitKind::M500Init:
        return Board::M500;
    case UnitKind::StockMtp:
    case UnitKind::StockAdb:
    case UnitKind::StockRecovery:
    case UnitKind::Fastboot:
    case UnitKind::Funeos:
    case UnitKind::FuneosNoAdb:
        break;
    }
    return Board::A105;
}

std::string unit_player(UnitKind k)
{
    switch (unit_board(k)) {
    case Board::A105:
        return kA105Board.board;
    case Board::DX160:
        return kDX160Board.board;
    case Board::M500:
        return kM500Board.board;
    case Board::A30: {
        std::string n = unit_kind_name(k);
        return k == UnitKind::A30Download ? "" : n.substr(0, n.find('-'));
    }
    case Board::Any:
        break;
    }
    return "";
}

Board player_board(const std::string& p)
{
    if (p == "a105")
        return Board::A105;
    if (sony_board(p))
        return Board::A30;
    if (p == "m500" && kM500Ships)
        return Board::M500;
    return p == "dx160" && kDX160Ships ? Board::DX160 : Board::Any;
}

std::string player_label(const std::string& p)
{
    if (const UptBoard* b = sony_board(p))
        return std::string("Sony ") + b->label + " series";
    if (p == "m500")
        return "HiBy M500";
    return p == "a105" ? "Sony NW-A105" : p == "dx160" ? "iBasso DX160" : "";
}

std::vector<std::string> shipped_players()
{
    std::vector<std::string> out = {"a105"};
    for (const UptBoard* b : kSonyBoards)
        if (sony_ships(*b))
            out.push_back(b->board);
    if (kDX160Ships)
        out.push_back("dx160");
    if (kM500Ships)
        out.push_back("m500");
    return out;
}

bool serial_form(const std::string& s)
{
    return s.size() == 16 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

bool stock_pid(uint16_t pid)
{
    return pid == kStockMtpPid ||
           std::find(std::begin(kStockAdbPids), std::end(kStockAdbPids), pid) != std::end(kStockAdbPids);
}

UnitKind unit_kind(const UsbDevice& d)
{
    bool adb = d.iface(0xff, 0x42, 0x01) != nullptr;
    if (d.vid == kMtkVid && d.pid == kMtkPid)
        return UnitKind::A30Download;
    if (d.vid == kSonyVid && kA40Ships && d.pid == kA40SonyPid)
        return UnitKind::A40Sony;
    if (d.vid == kSonyVid && d.pid == kA50SonyPid)
        return UnitKind::A50Sony;
    if (d.vid == kSonyVid && a30_sony_pid(d.pid))
        return UnitKind::A30Sony;
    if (d.vid == kGoogleVid && funeos_pid(d.pid) && d.bcd == kA30Bcd &&
        (d.serial.empty() || d.serial.rfind("fune_a30_", 0) == 0))
        return UnitKind::A30Funeos;
    if (d.vid == kGoogleVid && funeos_pid(d.pid) && kA40Ships && d.bcd == kA40Bcd &&
        (d.serial.empty() || d.serial.rfind("fune_a40_", 0) == 0))
        return UnitKind::A40Funeos;
    if (d.vid == kGoogleVid && funeos_pid(d.pid) && d.bcd == kA50Bcd &&
        (d.serial.empty() || d.serial.rfind("fune_a50_", 0) == 0))
        return UnitKind::A50Funeos;
    if (d.vid == kRockVid && d.pid == kRockLoaderPid)
        return d.bcd_usb & 1 ? UnitKind::DX160Loader : UnitKind::DX160Maskrom;
    if (d.vid == kRockVid && listed(kDX160AdbPids, d.pid) && adb && (d.product.empty() || d.product == "DX160"))
        return UnitKind::DX160Android;
    if (d.vid == kRockVid && listed(kDX160MtpPids, d.pid) && d.product == "DX160")
        return UnitKind::DX160Mtp;
    if (d.vid == kGoogleVid && (d.pid == kFuneosPid || d.pid == kFuneosMtpPid) &&
        (d.serial.rfind("fune_dx160_", 0) == 0 || (d.bcd == kDX160Bcd && d.serial.empty())))
        return UnitKind::DX160Funeos;
    if (kM500Ships && d.vid == kGoogleVid && (d.pid == m500_guess::kInitPid || d.pid == kFuneosMtpPid) &&
        (d.serial.rfind(kM500Serial, 0) == 0 || d.serial == kM500OldSerial ||
         (d.bcd == m500_guess::kInitBcd && d.serial.empty())))
        return UnitKind::M500Init;
    if (kM500Ships && d.vid == kGoogleVid && listed(m500_guess::kFastbootPids, d.pid) && d.iface(0xff, 0x42, 0x03))
        return UnitKind::M500Fastboot;
    if (kM500Ships && d.vid == kGoogleVid && adb &&
        (listed(m500_guess::kAdbPids, d.pid) ||
         (listed(m500_guess::kMtpAdbPids, d.pid) && d.product == m500_guess::kProduct)))
        return UnitKind::M500Android;
    if (d.vid == kSonyVid)
        return !a105_ids(d) ? UnitKind::None : adb ? UnitKind::StockAdb : UnitKind::StockMtp;
    if (d.vid == kGoogleVid && d.pid == kRecoveryPid && recovery_named(d))
        return UnitKind::StockRecovery;
    if (d.vid == kUbootVid && d.pid == kUbootPid && d.iface(0xff, 0x42, 0x03))
        return UnitKind::Fastboot;
    bool named = d.serial.empty() || d.serial.rfind("fune_a105_", 0) == 0 || d.serial.rfind("funeos_a105_", 0) == 0;
    if (d.vid == kGoogleVid && funeos_pid(d.pid) && adb && named)
        return UnitKind::Funeos;
    if (d.vid == kGoogleVid && funeos_pid(d.pid) && !adb && named && (!d.serial.empty() || d.bcd == kA105Bcd))
        return UnitKind::FuneosNoAdb;
    if (d.vid == kAudioVid && d.pid == kAudioPid && d.product == kA105Product && named)
        return adb && d.access != UsbError::NoDriver ? UnitKind::Funeos : UnitKind::FuneosNoAdb;
    return UnitKind::None;
}

UnitKind a345_mode(UsbDevice d)
{
    if ((d.vid != kSonyVid || d.pid != kA345AudioPid) &&
        (d.vid != kGoogleVid || (d.pid != kFuneosMtpPid && d.pid != kFuneosWebPid)))
        return UnitKind::None;
    d.vid = kGoogleVid;
    d.pid = kFuneosPid;
    UnitKind k = unit_kind(d);
    return unit_board(k) == Board::A30 ? k : UnitKind::None;
}

bool unit_serials(const std::string& data, std::vector<std::string>& out, std::string* why)
{
    std::string e;
    if (list_dir(path_join(data, "units"), out, &e))
        return true;
    if (why)
        *why = "The installer's unit folder did not read (" + e + ").";
    return false;
}

UnitSeen unit_seen(const UsbDevice& d, const std::string& data, const std::string& bound, bool loader_busy, Board run,
                   bool download)
{
    UnitSeen u;
    if (d.access == UsbError::NoDevice)
        return u;
    bool rock = run == Board::DX160 || run == Board::Any;
    UnitKind k = unit_kind(d);
    if (k == UnitKind::None && d.vid == kGoogleVid && d.pid == kRecoveryPid && known_serial(d, data, bound, u.why))
        k = UnitKind::StockRecovery;
    if (!u.why.empty() || k == UnitKind::None || (k == UnitKind::A30Download && !download) || (rock_loader(k) && !rock))
        return u;
    if (m500_shared(k) && run != Board::M500)
        return u;
    u.kind = k;
    u.sure = !nothing_read(d) || a105_ids(d) || (run == Board::A30 && a30_ids(d)) ||
             (rock && unit_board(k) == Board::DX160) || (k == UnitKind::Fastboot && loader_busy) ||
             (run == Board::M500 && unit_board(k) == Board::M500);
    return u;
}

UnitPick unit_pick(const std::vector<UsbDevice>& list, const std::string& data, const std::string& bound,
                   bool loader_busy, Board run, bool download)
{
    UnitPick p;
    std::vector<UnitPick> units, sure;
    bool a105 = false, a30 = false;
    for (const UsbDevice& d : list) {
        UnitSeen u = unit_seen(d, data, bound, loader_busy, run, download);
        if (!u.why.empty()) {
            p.state = "units-unread";
            p.why = u.why;
            return p;
        }
        if (u.kind == UnitKind::None)
            continue;
        a105 = a105 || unit_board(u.kind) == Board::A105;
        a30 = a30 || unit_board(u.kind) == Board::A30;
        units.push_back({"", d, u.kind});
        if (u.sure)
            sure.push_back(units.back());
    }
    auto other = [&](const UnitPick& u) {
        Board b = unit_board(u.kind);
        if (!board_ships(b))
            return true;
        if (run != Board::Any)
            return b != run;
        bool loose = a30 && (rock_loader(u.kind) || nothing_read(u.dev));
        return (b == Board::A30 || b == Board::DX160 || b == Board::M500) && (a105 || (b == Board::DX160 && loose));
    };
    p.others = (int)std::count_if(units.begin(), units.end(), other);
    units.erase(std::remove_if(units.begin(), units.end(), other), units.end());
    sure.erase(std::remove_if(sure.begin(), sure.end(), other), sure.end());
    if (!sure.empty())
        units = sure;
    else
        for (const UnitPick& u : units)
            if ((u.dev.access == UsbError::Access || u.dev.access == UsbError::Busy) &&
                unit_board(u.kind) != Board::A30) {
                p.state = open_state(u.dev.access);
                return p;
            }
    if (units.empty()) {
        p.state = "none";
        return p;
    }
    for (const UnitPick& u : units)
        if (unit_board(u.kind) != unit_board(units[0].kind) || unit_tail(u.dev) != unit_tail(units[0].dev) ||
            (unit_board(u.kind) == Board::A30 && u.kind != units[0].kind) ||
            (units.size() > 1 && unit_tail(u.dev).empty())) {
            p.state = "two-units";
            return p;
        }
    return units[0];
}

bool driver_missing(const UsbDevice& d, UnitKind k)
{
    if (d.access != UsbError::NoDriver || unit_board(k) == Board::A30)
        return false;
    if (k == UnitKind::M500Init || k == UnitKind::DX160Funeos)
        return d.iface(0xff, 0x42, 0x01) != nullptr;
    return k != UnitKind::StockMtp && k != UnitKind::StockRecovery && k != UnitKind::FuneosNoAdb &&
           k != UnitKind::DX160Mtp;
}

std::string no_driver_text(const UsbDevice& d)
{
    UnitKind k = unit_kind(d);
    bool mode = d.vid == kGoogleVid && (d.pid == kFuneosMtpPid || d.pid == kFuneosWebPid);
    if (mode && k != UnitKind::M500Android)
        return kDriverMode;
    return k == UnitKind::Fastboot || k == UnitKind::M500Fastboot ? kDriverLoader
           : k == UnitKind::DX160Loader                           ? kDriverRk
           : k == UnitKind::A30Download                           ? kDriverDownload
                                                                  : gate_text(Gate::Driver);
}

std::string udev_command()
{
    std::vector<std::string> ids, matches;
    auto adb_ids = [&](const std::string& vid, const auto& list) {
        std::string pids;
        for (uint16_t p : list) {
            char h[8];
            snprintf(h, sizeof h, "%04x", p);
            pids += std::string(pids.empty() ? "" : "|") + h;
            matches.push_back("idVendor=" + vid + " --attr-match=idProduct=" + h +
                              " --property-match='ID_USB_INTERFACES=*:ff4201:*'");
        }
        ids.push_back("ATTR{idVendor}==\"" + vid + "\", ATTR{idProduct}==\"" + pids +
                      "\", ENV{ID_USB_INTERFACES}==\"*:ff4201:*\"");
    };
    adb_ids("054c", kStockAdbPids);
    for (const char* i : {"ATTR{idVendor}==\"0525\", ATTR{idProduct}==\"a4a5\"",
                          "ATTR{idVendor}==\"18d1\", ATTR{idProduct}==\"4ee7\", ATTR{manufacturer}==\"Sony\", "
                          "ATTR{product}==\"NW-A100Series\"",
                          "ATTR{idVendor}==\"18d1\", ATTR{idProduct}==\"d002\"",
                          "ATTR{idVendor}==\"18d1\", ATTR{idProduct}==\"4ee2\"",
                          "ATTR{idVendor}==\"18d1\", ATTR{idProduct}==\"4eec\"",
                          "ATTR{idVendor}==\"22e1\", ATTR{idProduct}==\"f008\", ATTR{product}==\"fune a105\""})
        ids.push_back(i);
    for (const char* m : {"idVendor=0525 --attr-match=idProduct=a4a5",
                          "idVendor=18d1 --attr-match=idProduct=4ee7 --attr-match=manufacturer=Sony "
                          "--attr-match=product=NW-A100Series",
                          "idVendor=18d1 --attr-match=idProduct=d002", "idVendor=18d1 --attr-match=idProduct=4ee2",
                          "idVendor=18d1 --attr-match=idProduct=4eec",
                          "idVendor=22e1 --attr-match=idProduct=f008"})
        matches.push_back(m);
    if (kDX160Ships) {
        adb_ids("2207", kDX160AdbPids);
        ids.push_back("ATTR{idVendor}==\"2207\", ATTR{idProduct}==\"330a\", ATTR{version}==\"*2.01\"");
        matches.push_back("idVendor=2207 --attr-match=idProduct=330a");
    }
    if (kM500Ships) {
        adb_ids("18d1", m500_guess::kAdbPids);
        adb_ids("18d1", m500_guess::kMtpAdbPids);
        for (uint16_t p : m500_guess::kFastbootPids) {
            char h[8];
            snprintf(h, sizeof h, "%04x", p);
            ids.push_back(std::string("ATTR{idVendor}==\"18d1\", ATTR{idProduct}==\"") + h + "\"");
            matches.push_back(std::string("idVendor=18d1 --attr-match=idProduct=") + h);
        }
    }
    ids.push_back("ATTR{idVendor}==\"0e8d\", ATTR{idProduct}==\"2000\", ENV{ID_MM_DEVICE_IGNORE}=\"1\"");
    matches.push_back("idVendor=0e8d --attr-match=idProduct=2000");
    std::string c = "printf '%s\\n'";
    for (const std::string& i : ids)
        c += " 'SUBSYSTEM==\"usb\", " + i + ", TAG+=\"uaccess\"'";
    c += " | sudo tee /etc/udev/rules.d/70-funeos-a105.rules > /dev/null && sudo udevadm control --reload";
    for (const std::string& m : matches)
        c += " && sudo udevadm trigger --subsystem-match=usb --attr-match=" + m;
    return c;
}

std::string lower(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return s;
}

bool serial_unread(const UsbDevice& d)
{
    return unit_kind(d) == UnitKind::M500Android &&
           std::none_of(d.serial.begin(), d.serial.end(), [](unsigned char c) { return std::isalnum(c) != 0; });
}

std::string unit_tail(const UsbDevice& d)
{
    UnitKind k = unit_kind(d);
    if (k == UnitKind::DX160Funeos || k == UnitKind::DX160Loader || k == UnitKind::M500Init || serial_unread(d))
        return "";
    return lower(d.serial.size() >= 4 ? d.serial.substr(d.serial.size() - 4) : d.serial);
}

std::string a30_cid(const uint8_t* cid, std::string& why)
{
    why.clear();
    bool zero = std::all_of(cid, cid + kCidLen, [](uint8_t b) { return b == 0; });
    bool ones = std::all_of(cid, cid + kCidLen, [](uint8_t b) { return b == 0xff; });
    if (zero || ones)
        why = std::string("The player's eMMC CID reads all ") + (zero ? "zero." : "ones.");
    else if (!(cid[kCidLen - 1] & 1) || (cid[kCidLen - 1] >> 1) != crc7(cid, kCidLen - 1))
        why = "The player's eMMC CID has a bad CRC7 or stop bit.";
    return why.empty() ? hex(cid, kCidLen) : "";
}

std::string key_cid(const std::string& key)
{
    for (const UptBoard* b : kSonyBoards) {
        std::string pre = std::string(b->board) + "-";
        if (key.rfind(pre, 0) == 0 && unit_key_ok(key))
            return key.substr(pre.size());
    }
    if (key.rfind(kA345Prefix, 0) == 0 && unit_key_ok(key))
        return key.substr(std::string(kA345Prefix).size());
    return "";
}

bool unit_key_ok(const std::string& key)
{
    std::string low = lower(key);
    auto hex_key = [&](const std::string& pre, size_t bytes) {
        return key == low && key.size() == pre.size() + 2 * bytes &&
               key.find_first_not_of("0123456789abcdef", pre.size()) == std::string::npos;
    };
    for (const UptBoard* b : kSonyBoards)
        if (low.rfind(std::string(b->board) + "-", 0) == 0)
            return hex_key(std::string(b->board) + "-", kCidLen);
    if (low.rfind(kA345Prefix, 0) == 0)
        return hex_key(kA345Prefix, kCidLen);
    if (low.rfind(kDX160Prefix, 0) == 0)
        return hex_key(kDX160Prefix, kUuidLen);
    if (low.rfind(kM500Prefix, 0) == 0) {
        size_t n = std::string(kM500Prefix).size();
        return key == low && key.size() > n && key.size() <= 64 &&
               key.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz", n) == std::string::npos;
    }
    return !key.empty() && key.size() <= 64 && key[0] != '.' &&
           key.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-") ==
               std::string::npos;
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

std::string bootconfig_value(const std::string& text, const std::string& key)
{
    std::istringstream in(text);
    std::string line, v;
    while (std::getline(in, line)) {
        size_t q = line.find('"'), e = q == std::string::npos ? q : line.find('"', q + 1);
        if (line.compare(0, key.size(), key) == 0 && e != std::string::npos &&
            trimmed(line.substr(key.size(), q - key.size())) == "=")
            v = line.substr(q + 1, e - q - 1);
    }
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

ModelRead model_read(Adb& a, bool recovery)
{
    ModelRead m;
    std::string seen = shell(a, "test -e /tmp/funeos/funeos.mode && echo mode; test -e /tmp/funeos/funeos.vendor && "
                                "echo vendor; true",
                             &m.answered);
    bool mode = false, vendor = false;
    std::istringstream in(seen);
    for (std::string w; in >> w;) {
        mode = mode || w == "mode";
        vendor = vendor || w == "vendor";
    }
    if (!m.answered || (!mode && !recovery))
        return m;
    m.ready = true;
    if (!vendor) {
        m.cause = "vendor not mounted";
        return m;
    }
    m.model = prop_value(shell(a, "grep '^ro.product.vendor.name=' /vendor/build.prop"), "ro.product.vendor.name");
    if (m.model.empty())
        m.cause = "vendor names no model";
    return m;
}

FuneosRead funeos_read(Adb& a, const std::string& root)
{
    FuneosRead f;
    std::string cmd = "r=" + quoted(root) + "; for f in board version seq build; do echo \"$f $(cat $r/etc/funeos/$f "
                      "2>/dev/null)\"; done; for p in $(pidof funeos); do x=$(readlink /proc/$p/exe) || continue; "
                      "echo \"exe $x\"; case $x in */funeos/player/funeos*) echo \"pick $(" +
                      (root.empty() ? std::string() : "chroot $r ") +
                      "/usr/bin/funeos-plslot pick 2>/dev/null)\" ;; esac; break; done; true";
    bool ok = false;
    std::istringstream in(shell(a, cmd, &ok));
    if (!ok) {
        f.why = "adb did not answer (" + a.error() + ")";
        return f;
    }
    bool slot = false;
    for (std::string line; std::getline(in, line);) {
        std::istringstream words(line);
        std::string key, v, version, seq;
        words >> key >> v >> version >> seq;
        if (key == "board")
            f.board = v;
        else if (key == "version")
            f.version = v;
        else if (key == "seq")
            f.seq = seq_of(v);
        else if (key == "build")
            f.build = v;
        else if (key == "exe")
            slot = v.size() >= sizeof kSlotPlayer - 1 && v.compare(v.size() - (sizeof kSlotPlayer - 1),
                                                                  std::string::npos, kSlotPlayer) == 0;
        else if (key == "pick" && v + " " == instwords::kPickRun && seq_of(seq)) {
            f.player = version;
            f.player_seq = seq_of(seq);
        }
    }
    f.read = f.seq && (!slot || f.player_seq);
    if (!f.seq)
        f.why = "no version in /etc/funeos/seq";
    else if (!f.read)
        f.why = "the player update gave no version";
    return f;
}

Against funeos_against(const FuneosRead& f, uint32_t seq)
{
    if (!f.seq || !seq)
        return Against::Unread;
    if (f.seq >= seq)
        return f.seq == seq ? Against::Same : Against::Newer;
    if (!f.read)
        return Against::Unread;
    return f.runs() == seq ? Against::Same : f.runs() < seq ? Against::Older : Against::Newer;
}

UnitStatus unit_status(StatusIo& io)
{
    UnitStatus st;
    std::string why;
    bool busy = !busy_loader_serial(io.data, true, why).empty();
    UnitPick p = unit_pick(io.usb.list(), io.data, "", busy, Board::Any, true);
    if (!why.empty() || !p.why.empty()) {
        st.state = "error";
        st.notes.push_back((why.empty() ? p.why : why) + " The player is not probed.");
        return st;
    }
    if (!p.state.empty()) {
        st.state = p.state;
        st.notes.push_back(p.state == "none"        ? gate_text(p.others ? Gate::OtherBoard : Gate::Plug)
                           : p.state == "two-units" ? gate_text(Gate::One)
                           : p.state == "busy"      ? gate_text(Gate::Busy)
                                                    : gate_text(Gate::Udev, {udev_command()}));
        return st;
    }
    const UsbDevice& d = p.dev;
    UnitKind k = p.kind;
    st.usb_serial = d.serial;
    st.serial = k == UnitKind::Funeos || k == UnitKind::FuneosNoAdb || unit_board(k) != Board::A105 ? "" : d.serial;
    if (d.serial.empty() && d.serial_named)
        st.notes.push_back("usb serial did not read" + (d.serial_error.empty() ? "" : " (" + d.serial_error + ")"));
    if (d.access == UsbError::Access && k != UnitKind::StockRecovery && unit_board(k) != Board::A30) {
#ifdef _WIN32
        st.state = "busy";
        st.notes.push_back(gate_text(Gate::Busy));
#else
        st.state = "noperm";
        st.notes.push_back(gate_text(Gate::Udev, {udev_command()}));
#endif
        return st;
    }
    if (driver_missing(d, k)) {
        st.state = k == UnitKind::StockAdb         ? "stock-nodriver"
                   : k == UnitKind::Fastboot       ? "fastboot-nodriver"
                   : unit_board(k) == Board::DX160 ? "dx160-nodriver"
                   : unit_board(k) == Board::M500  ? "m500-nodriver"
                                                   : "funeos-nodriver";
        st.notes.push_back(no_driver_text(d));
        return st;
    }
    switch (k) {
    case UnitKind::StockMtp:
        st.state = "stock-mtp";
        st.mode = "stock Android, USB debugging off";
        st.notes.push_back(gate_text(Gate::Prepare));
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
    case UnitKind::FuneosNoAdb:
        st.state = "funeos-noadb";
        st.mode = "funeOS, USB debugging off";
        st.notes.push_back(std::string(kNoAdbNote) + ".");
        break;
    case UnitKind::DX160Android:
        if (d.product == "DX160") {
            dx160_status(io, d, st);
        } else {
            st.state = unit_kind_name(k);
            st.notes.push_back("the USB product name does not read DX160, so status read nothing over adb");
        }
        break;
    case UnitKind::A30Funeos:
    case UnitKind::A40Funeos:
    case UnitKind::A50Funeos:
    case UnitKind::DX160Funeos:
    case UnitKind::M500Init:
        st.state = unit_kind_name(k);
        fune_status(io, d, st, k == UnitKind::M500Init ? kM500Rootfs : "");
        break;
    case UnitKind::A30Sony:
    case UnitKind::A30Download:
    case UnitKind::A40Sony:
    case UnitKind::A50Sony:
    case UnitKind::DX160Loader:
    case UnitKind::DX160Maskrom:
    case UnitKind::M500Android:
    case UnitKind::M500Fastboot:
        st.state = unit_kind_name(k);
        break;
    case UnitKind::DX160Mtp:
        st.state = unit_kind_name(k);
        st.notes.push_back(std::string("Turn on USB debugging. ") + kDX160AndroidAdb + ".");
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
            t += std::string(k) + ": " + shown_text(v, false) + "\n";
    };
    add("serial", s.serial);
    if (s.usb_serial != s.serial)
        add("usb serial", s.usb_serial);
    add("mode", s.mode);
    add("model", s.model);
    add("version", s.version);
    if (s.fune.seq)
        add("version", "funeOS " + s.fune.version + ", seq " + std::to_string(s.fune.seq));
    if (s.fune.player_seq)
        add("player update", s.fune.player + ", seq " + std::to_string(s.fune.player_seq));
    if (!s.fune.why.empty())
        add("version not read", s.fune.why);
    add("orientation", s.orientation);
    add("bootloader", s.bootloader);
    add("unit lock", s.devlock);
    add("adb key", s.fingerprint);
    for (const std::string& n : s.notes)
        t += "  " + shown_text(n, true) + "\n";
    return t;
}

}
