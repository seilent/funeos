#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <sstream>

#include "../../player/gfx/m500libs.h"
#include "../../player/sig/sig.h"
#include "adb.h"
#include "fastboot.h"
#include "flow.h"
#include "ops.h"
#include "os.h"

namespace fd::inst {

namespace {

constexpr uint64_t kPollMs = 2000, kTickMs = 2000, kMb = 1000000, kLeaveMs = 15000, kWindowMs = 60000,
                   kPulledMs = 10000, kBackMs = 15000;
constexpr uint64_t kBackBoundMs = 60000, kBootBoundMs = 600000, kApplyBoundMs = 900000, kReadyMs = 300000;
constexpr uint64_t kSetupShownMs = 120000;
constexpr uint64_t kSeqMs = 40000;
constexpr uint64_t kOrderlyMs = 75000;
constexpr size_t kMapCap = 32 * 1024;
constexpr uint64_t kMapMs = 30000;
constexpr size_t kChunk = 4 * kSyncDataMax;
constexpr const char *kUserdata = "userdata", *kMetadata = "metadata";
constexpr const char* kOwnStarts = "7";
constexpr const char* kM500HibySlot = "/mnt/ud/funeos/hiby.slot";
constexpr const char* kM500SlotTool = "/usr/libexec/funeos-m500slot";
constexpr const char* kM500BootId = "/proc/sys/kernel/random/boot_id";
constexpr const char* kM500Held = "/tmp/funeos/restart.held";
constexpr const char* kChargerOn =
    "e=/sys/bus/i2c/devices/2-004b/mp2731_charge_enable; [ ! -e $e ] || echo 1 > $e; "
    "l=/sys/class/power_supply/mp2731-charger/charge_control_limit; "
    "[ \"$(cat $l 2> /dev/null)\" != 1000000 ] || echo 4000000 > $l";
constexpr const char* kOrderlyRestart = R"sh(b=/m500w/busybox r={0} h={1}
f() { PATH=/bin:/usr/bin:/sbin:/usr/sbin FUNEOS_DATA_DIR=/data/funeos $b chroot $r /bin/sh /usr/bin/funeos.sh $1; }
c() { $b awk '$2 ~ "/mnt/sd_0$" { print $2 }' /proc/mounts; }
o=1 i=0
$b grep -q " $r/proc " /proc/mounts || o=0
while [ $o = 1 ] && [ $i -lt 3 ]; do f stop && o=0; i=$((i + 1)); done
i=0
while [ $o = 0 ] && [ -n "$(c)" ] && [ $i -lt 10 ]; do
for m in $(c); do $b umount $m; done
[ -z "$(c)" ] || $b sleep 1
i=$((i + 1))
done
sync
if [ $o = 0 ] && [ -z "$(c)" ] && [ -z "$($b pidof funeos)" ]; then
{2}
sync
$b reboot -f
$b sleep 20
fi
echo "stop $o card $(c)" > $h
until f restart; do
$b sleep 5
[ -e $h ] || break
done)sh";
constexpr char kFormatMark[] = "funeos-userdata-format-1";
constexpr size_t kFormatMarkLen = 4096;
const char* const kParts[] = {"boot", "init_boot"};
const char* const kEntries[] = {"boot", "initboot"};
const char* const kProps[] = {"ro.product.brand", "ro.product.device", "ro.serialno", "ro.boot.slot_suffix",
                              "ro.boot.flash.locked", "ro.boot.verifiedbootstate", m500_guess::kFwProp,
                              m500_guess::kFwBuildProp};

std::string apply_why(const std::string& word)
{
    if (word == "file" || word == "statement" || word == "record")
        return kM500WhyCheck;
    if (word == "slot" || word == "node" || word == "unpack" || word == "write")
        return kM500WhyWrite;
    if (word == "space")
        return kM500WhySpace;
    return word == "busy" ? kM500WhyBusy : "";
}

std::string flow_write(const Journal& j, const std::string& part)
{
    std::string v;
    for (const auto& l : j.lines()) {
        if (l.first == "flow")
            v.clear();
        if (l.first == "write" && head_word(l.second) == part)
            v = l.second.size() > part.size() ? l.second.substr(part.size() + 1) : "";
    }
    return v;
}

M5Slots slots_of(const Journal& j)
{
    M5Slots k;
    std::string flow;
    for (const auto& l : j.lines()) {
        std::string word = head_word(l.second);
        int s = l.first == "hiby_slot" || l.first == "switch" ? slot_index(word) : -1;
        if (l.first == "flow")
            flow = word;
        else if (l.first == "write" && (word == kUserdata || word == kMetadata))
            k.touched = true;
        if (l.first == "done") {
            k.touched = false;
            k.ran = flow == "m500-install";
        }
        if (s >= 0 && l.first == "hiby_slot") {
            k.hiby = s;
            k.live = -1;
            k.seen = word == l.second;
            k.touched = k.ran = false;
        } else if (s >= 0) {
            k.live = s != k.hiby ? s : -1;
            k.put = s != k.hiby ? s : k.put;
            k.touched = true;
            k.ran = false;
        }
    }
    return k;
}

bool unswitched(const Journal& j, int slot)
{
    bool wrote = false;
    for (const auto& l : j.lines()) {
        if (l.first == "write" && head_word(l.second) == slot_part(kParts[0], slot))
            wrote = true;
        else if (l.first == "switch" && slot_index(head_word(l.second)) == slot)
            wrote = false;
    }
    return wrote;
}

bool flow_has(const Journal& j, const std::string& key, const std::string& value)
{
    bool got = false;
    for (const auto& l : j.lines()) {
        if (l.first == "flow")
            got = false;
        got = got || (l.first == key && l.second == value);
    }
    return got;
}

unsigned fw_number(const std::string& fw)
{
    unsigned major = 0, minor = 0;
    return sscanf(fw.c_str(), "%3u.%3u", &major, &minor) == 2 ? major * 1000 + minor : 0;
}

bool fw_fits(const std::string& fw) { return fw_number(fw) >= fw_number(m500_guess::kFwOldest); }

std::string fw_name(const std::string& fw) { return fw.substr(0, fw.find('_')); }

constexpr bool maps_differ()
{
    for (const auto& a : m500_guess::kFwMaps)
        for (const auto& b : m500_guess::kFwMaps) {
            bool same = true;
            for (size_t i = 0; i < std::size(a.sectors); i++)
                same = same && a.sectors[i] == b.sectors[i];
            if (same && &a != &b)
                return false;
        }
    return true;
}
static_assert(maps_differ());
static_assert(std::size(m500_guess::kMapParts) == std::size(m500_guess::kFwMaps[0].sectors));

bool map_fw(const std::string& text, const std::string& slot, std::string& fw)
{
    constexpr size_t kn = std::size(m500_guess::kMapParts);
    uint64_t size[kn] = {};
    int seen[kn] = {}, at = -1, heads = 0;
    bool right = false;
    for (const std::string& line : lines_of(text)) {
        std::string l = trimmed(line);
        unsigned long long from = 0, to = 0;
        if (l.rfind("Slot ", 0) == 0) {
            heads++;
            right = l == std::string("Slot ") + (slot == "a" ? "0:" : "1:");
        } else if (l.rfind("Name: ", 0) == 0) {
            at = -1;
            for (size_t i = 0; i < kn; i++)
                if (l.substr(6) == std::string(m500_guess::kMapParts[i]) + "_" + slot) {
                    at = (int)i;
                    seen[i]++;
                }
        } else if (at >= 0 && sscanf(l.c_str(), "%llu .. %llu linear", &from, &to) == 2) {
            if (from != size[at] || to < from)
                return false;
            size[at] = to + 1;
        }
    }
    if (heads != 1 || !right || std::any_of(seen, seen + kn, [](int n) { return n != 1; }))
        return false;
    for (const auto& m : m500_guess::kFwMaps)
        if (std::equal(size, size + kn, m.sectors)) {
            fw = m.fw;
            return true;
        }
    return false;
}

std::string fw_text(const std::string& fw)
{
    return fill(kM500TooOld, {fw.empty() ? std::string(kM500FwUnread) : journal_shown(fw_name(fw))});
}

std::string fw_note(const std::string& fw, bool updates)
{
    const std::string tested = m500_guess::kFwTested, name = fw_name(tested);
    if (fw.empty() || fw == tested || fw == name)
        return "";
    bool same = fw_name(fw) == name;
    std::string text = fill(kM500FwOther, {same ? tested : name, journal_shown(same ? fw : fw_name(fw))});
    if (updates && fw_number(fw) < fw_number(tested))
        text += " " + fill(kM500FwFirst, {name});
    return text + "\n\n";
}

std::string mb(uint64_t n) { return std::to_string((n + kMb / 2) / kMb); }

struct Stage {
    bool read = false, start = false, window = false;
    std::string board, board_why, inode;
};

Stage stage_of(Adb& a)
{
    std::string out;
    int rc = -1;
    Stage st;
    st.read = sh(a,
                 "test -x " + quoted(kM500Start) + " && echo start && { b=$(cat " + quoted(kM500BoardFile) +
                     " 2>&1) && [ -n \"$b\" ] && echo \"board ok $b\" || echo \"board fail ${b:-empty}\"; } && " +
                     "set -- $(ls -di " + quoted(kM500Rootfs) + "); echo \"inode $1\"; test -e " + quoted(kM500Window) +
                     " && echo window; true",
                 out, rc) &&
              rc == 0;
    for (const std::string& l : lines_of(out)) {
        std::string t = trimmed(l);
        st.start = st.start || t == "start";
        st.window = st.window || t == "window";
        if (t == "board ok")
            st.board_why = "empty";
        if (t.rfind("board fail", 0) == 0)
            st.board_why = trimmed(t.substr(10));
        if (t.rfind("board ok ", 0) == 0)
            st.board = trimmed(t.substr(9));
        if (t.rfind("inode ", 0) == 0)
            st.inode = trimmed(t.substr(6));
    }
    return st;
}

bool first_install(const Journal& j, const std::string& kind)
{
    return kind == "m500-install" && j.get("rootfs_inode").empty();
}

void charger_on(Adb& a, Log& log)
{
    std::string out;
    int rc = -1;
    bool ran = sh(a, kChargerOn, out, rc);
    if (!ran || rc != 0)
        log.line("m500 the charger was not set back before the restart (" + (ran ? "exit " + std::to_string(rc) : a.error()) + ")");
}

void link_power_off(Adb& a, Log& log)
{
    std::string out, f = quoted(kM500LinkPower);
    int rc = -1;
    if (sh(a, "if [ -e " + f + " ]; then echo 0 > " + f + " && cat " + f + "; else echo none; fi", out, rc))
        log.line("m500 usb link power management: " + journal_shown(trimmed(out)) + ", exit " + std::to_string(rc));
}

void orderly_restart(Adb& a, Log& log)
{
    std::string out, script = fill(kOrderlyRestart, {kM500Rootfs, kM500Held, kChargerOn});
    int rc = -1;
    bool ran = sh(a, "b=/m500w/busybox; rm -f " + quoted(kM500Held) + "; (trap '' HUP; exec $b setsid $b sh -c " +
                         quoted(script) + ") > /dev/null 2>&1 < /dev/null & $b sleep 1; echo sent",
                  out, rc);
    if (!ran || trimmed(out) != "sent")
        log.line("m500 the restart was not sent (" + (ran ? "exit " + std::to_string(rc) : a.error()) + ")");
}

bool window_off(Adb& a, Log& log)
{
    std::string out;
    int rc = -1;
    std::string w = quoted(kM500Window), u = quoted(std::string(kM500Window) + ".used");
    bool ran = sh(a, "if [ -e " + w + " ] || [ -e " + u + " ]; then rm -f " + w + " " + u + " && sync && echo closed; fi",
                  out, rc);
    if (!ran || rc != 0) {
        log.line("m500 the install window was not removed (" + (ran ? "exit " + std::to_string(rc) : a.error()) + ")");
        return false;
    }
    if (trimmed(out) != "closed")
        return false;
    charger_on(a, log);
    if (!a.reboot()) {
        log.line("m500 the restart that closes the install window was not sent (" + a.error() + ")");
        return false;
    }
    return true;
}

bool swapped(const Journal& j, const std::string& inode)
{
    std::string was = j.get("rootfs_inode");
    return was.empty() || (!inode.empty() && inode != was);
}

bool erased_since(const Journal& j, const std::string& key)
{
    bool erased = false;
    for (const auto& l : j.lines()) {
        if (l.first == "flow" || l.first == key)
            erased = false;
        else if (l.first == "write" && head_word(l.second) == kUserdata)
            erased = true;
    }
    return erased;
}

bool funeos_kept(const Journal& j)
{
    bool kept = false;
    for (const auto& l : j.lines()) {
        if (l.first == "flow" || (l.first == "write" && head_word(l.second) == kUserdata) ||
            (l.first == "apply_failed" && l.second == "part"))
            kept = false;
        else if (l.first == "apply")
            kept = true;
    }
    return kept || !j.get("rootfs_inode").empty();
}

std::string seen_word(UnitKind k)
{
    return k == UnitKind::M500Init       ? "init"
           : k == UnitKind::M500Android  ? "android"
           : k == UnitKind::M500Fastboot ? "fastboot"
                                         : "";
}

}

Flow::Step Flow::m500_step(const Seen& s)
{
    m5_.on = true;
    if (m5_.cut_at || s.dev.addr != m5_.addr)
        io_.log.line("m500 at usb address " + std::to_string(s.dev.addr));
    m5_.cut_at = 0;
    m5_.init = s.kind == UnitKind::M500Init ? s.dev.id : "";
    m5_.loader = s.kind == UnitKind::M500Fastboot;
    m5_.addr = s.dev.addr;
    m5_.seen_at = io_.clock.now_ms() + 1;
    if (m5_.boot_at)
        return m5_boot(s);
    bool fb = s.kind == UnitKind::M500Fastboot;
    if (m5_.left_at && !fb) {
        if (io_.clock.now_ms() + 1 - m5_.left_at >= kWindowMs) {
            m5_.left_at = 0;
            return told(Outcome::Failed, "to_fastboot", flow_wrote() ? kM500NotFastbootCut : kM500NotFastboot,
                        state_name());
        }
        wait_line(first_install(j_, kind_) ? kM500Restart1 : kToLoader);
        return again(kPollMs);
    }
    if (fb)
        m5_.left_at = 0;
    Step w;
    if (want_ == "install" && !m5_release(w))
        return w;
    if (s.kind == UnitKind::M500Android)
        return m5_android(s);
    if (fb)
        return m5_fastboot(s);
    if (s.dev.iface(0xff, 0x42, 0x01))
        return m5_init(s);
    show(Gate::M500Adb, {kM500FuneosAdb});
    return again();
}

Flow::Step Flow::m5_none(const Seen& s)
{
    if (m5_.boot_at)
        return m5_boot(s);
    if (gate_ == Gate::Reconnect)
        return again(kPollMs);
    if (m5_.cut_at) {
        if (io_.clock.now_ms() + 1 - m5_.cut_at < kBackMs) {
            wait_line(m5_.loader ? kM500LoaderBack : kM500UsbBack);
            return again(kPollMs);
        }
        m5_.cut_at = 0;
        m5_.cuts = kM500CutsMax;
        return reconnect();
    }
    Step w;
    if (io_.m500_bare && io_.m500_bare() && !m5_driver(w)) {
        if (m5_.left_at)
            m5_.left_at = io_.clock.now_ms() + 1;
        return w;
    }
    if (m5_.left_at) {
        if (io_.clock.now_ms() + 1 - m5_.left_at < kWindowMs) {
            wait_line(first_install(j_, kind_) ? kM500Restart1 : kToLoader);
            return again(kPollMs);
        }
        m5_.left_at = 0;
        return told(Outcome::Failed, "to_fastboot", flow_wrote() ? kM500NotFastbootCut : kM500NotFastboot,
                    state_name());
    }
    if (m5_.on && !bound_) {
        m5_.on = false;
        if (run_board() != Board::M500)
            return again();
    }
    if (!m5_.init.empty() && io_.clock.now_ms() + 1 - m5_.seen_at < kBackMs) {
        wait_line(kM500UsbBack);
        return again(kPollMs);
    }
    if (want_ == "install" && !m5_release(w))
        return w;
    show(s.others ? Gate::OtherBoard : Gate::M500Adb,
         {std::string(kM500EitherAdb) + (want_ == "m500-restore" || m5_before() ? kM500NextKey : "")});
    return again();
}

bool Flow::m5_before()
{
    if (m5_.before >= 0)
        return m5_.before > 0;
    std::vector<std::string> units;
    m5_.before = 0;
    unit_serials(io_.data, units, nullptr);
    for (const std::string& u : units) {
        std::string path = path_join(unit_dir(io_.data, u), kJournalFile), why;
        Journal old;
        if (u.rfind(kM500Prefix, 0) == 0 && unit_key_ok(u) && file_exists(path) && !is_link(path) &&
            old.open(path, why, false) && slots_of(old).put >= 0)
            m5_.before = 1;
    }
    return m5_.before > 0;
}

bool Flow::m5_release(Step& w)
{
    if (m5_.checked)
        return true;
    const M500Release* head = io_.release_m500;
    if (!head && !io_.fetch_m500) {
        w = told(Outcome::Failed, "release", fill(kA30NoRelease, {kM500Board.file, io_.ui.release_folder()}),
                 state_name());
        return false;
    }
    std::string text = std::string("Checking ") + kM500Board.file + ".";
    if (io_.release_say)
        io_.release_say(text);
    else
        wait_line(text);
    std::string why = head ? release_check(head->dir, release_policy(), m5_.rel) : io_.fetch_m500(m5_.rel);
    if (!why.empty()) {
        io_.log.line(why);
        w = io_.ui.cancelled() ? cancelled()
                               : told(Outcome::Failed, "release",
                                      head ? fill(kA30ReleaseBad, {head->upt, why, rerun_word()})
                                           : fill(kNotDownloaded, {why, io_.ui.retry(true)}),
                                      state_name());
        return false;
    }
    m5_.checked = true;
    version_line(m5_.rel.version);
    return true;
}

bool Flow::m5_props(Adb& a, const Seen& s, Step& w)
{
    std::string out, cmd;
    int rc = -1;
    for (const char* p : kProps)
        cmd += std::string(cmd.empty() ? "" : "; ") + "getprop " + p;
    bool ran = sh(a, cmd, out, rc);
    if (!ran || rc != 0) {
        w = a.restarted() ? session_lost(s)
                          : fail("Android on the player did not answer (" +
                                 (ran ? "exit " + std::to_string(rc) : a.error()) + ").");
        return false;
    }
    std::vector<std::string> l = lines_of(out);
    l.resize(std::size(kProps));
    for (std::string& p : l)
        p = trimmed(p);
    unread_ = 0;
    unanswered_ = 0;
    reads_.push_back("m500 android " + l[0] + " " + l[1] + " slot " + l[3] + " locked " + l[4] + " state " + l[5] +
                     " fw " + l[6] + " build " + l[7]);
    if (l[0] != m500_guess::kBrand || l[1] != m500_guess::kDevice) {
        show(Gate::NotM500);
        w = again(kPollMs);
        return false;
    }
    if (l[2].empty()) {
        w = fail("Android answers, but reports no serial number.");
        return false;
    }
    if (!serial_.empty() && lower(l[2]) != lower(serial_)) {
        show(Gate::Same, {journal_shown(l[2]), io_.ui.start_over(want_ == "install")});
        w = again();
        return false;
    }
    drop(Gate::Same);
    serial_ = l[2];
    m5_.model = l[0] + " " + l[1];
    m5_.slot = l[3];
    m5_.read_fw = l[6].empty() || fw_number(l[7]) == fw_number(l[6]) ? l[7] : l[6];
    if (want_ == "install" && (l[4] != "0" || l[5] != "orange")) {
        w = told(Outcome::Stopped, "locked", kM500Locked, state_name());
        return false;
    }
    if (want_ == "install" && !fw_fits(m5_.read_fw)) {
        w = told(Outcome::Stopped, "old_firmware", fw_text(m5_.read_fw), state_name());
        return false;
    }
    if (want_ == "install" && !m5_known(a, s, w))
        return false;
    if (want_ == "install")
        m5_touch(a);
    m5_.props = true;
    return true;
}

void Flow::m5_touch(Adb& a)
{
    std::string out, name, touch;
    int rc = -1, inputs = 0;
    if (!sh(a, "getevent -lp | grep -e name: -e ABS_MT_POSITION_X", out, rc))
        return;
    for (const std::string& l : lines_of(out)) {
        size_t at = l.find('"'), end = l.rfind('"');
        if (l.find("ABS_MT_POSITION_X") != std::string::npos) {
            touch += (touch.empty() ? "" : ", ") + journal_shown(name);
        } else if (l.find("name:") != std::string::npos) {
            name = at == end ? "" : l.substr(at + 1, end - at - 1);
            inputs++;
        }
    }
    io_.log.line("m500 touch: " + (touch.empty() ? "none of " + std::to_string(inputs) + " inputs" : touch));
}

bool Flow::m5_known(Adb& a, const Seen& s, Step& w)
{
    std::string cmd, out;
    int rc = -1;
    bool known = true;
    for (const M500Lib& l : kM500Libs)
        cmd += std::string(cmd.empty() ? "" : "; ") + "sha256sum " + (l.system ? "/system" : "/vendor") + "/lib64/" +
               l.name + " 2>&1";
    bool ran = sh(a, cmd, out, rc);
    if (!ran) {
        w = a.restarted() ? session_lost(s) : fail("Android on the player did not answer (" + a.error() + ").");
        return false;
    }
    std::vector<std::string> l = lines_of(out);
    l.resize(std::size(kM500Libs));
    for (size_t i = 0; i < l.size(); i++) {
        std::string sum = head_word(trimmed(l[i]));
        if (sum == kM500Libs[i].sha256)
            continue;
        bool read = sum.size() == 64;
        io_.log.line(std::string("m500 ") + kM500Libs[i].name + (read ? " is another file, sha256 " + sum
                                                                        : " did not read: " + journal_shown(l[i])));
        known = false;
    }
    if (known)
        return true;
    w = told(Outcome::Stopped, "unknown_files", fill(kM500Unknown, {m5_.rel.version}), state_name());
    return false;
}

bool Flow::m5_ours(Adb& a, const Seen& s, Step& w)
{
    std::string boot;
    if (!sh_cat(a, "/proc/bootconfig", boot)) {
        w = a.restarted() ? session_lost(s)
                          : fail("funeOS on the player did not report its boot settings (" + a.error() + ").");
        return false;
    }
    unread_ = 0;
    unanswered_ = 0;
    std::string serial = bootconfig_value(boot, "androidboot.serialno");
    if (!m5_.bound)
        reads_.push_back(std::string("m500 ") + unit_kind_name(s.kind));
    if (serial.empty()) {
        w = fail("funeOS answers, but reports no serial number.");
        return false;
    }
    if (!serial_.empty() && lower(serial) != lower(serial_)) {
        show(Gate::Same, {journal_shown(serial), io_.ui.start_over(want_ == "install")});
        w = again();
        return false;
    }
    drop(Gate::Same);
    if (m5_.bound)
        return true;
    serial_ = serial;
    if (m5_.model.empty())
        m5_.model = "funeos m500";
    if (!m5_bind(s, w))
        return false;
    int ran = m5_.runs = slot_index(trimmed(bootconfig_value(boot, "androidboot.slot_suffix")));
    M5Slots k = slots_of(j_);
    if (ran < 0 || (k.live == ran && k.hiby == 1 - ran))
        return true;
    if ((k.hiby == 1 - ran || j_.add("hiby_slot", slot_letter(1 - ran) + " inferred")) &&
        j_.add("switch", slot_letter(ran)))
        return true;
    w = journal_failed();
    return false;
}

bool Flow::m5_fb_ours(Fastboot& fb, const Seen& s, Step& w)
{
    if (fb.probe() != FbProbe::Ours) {
        io_.log.line("m500 fastboot probe " + fb.probe_text());
        w = m5_stop("loader", fill(kM500NotLoader, {journal_shown(fb.probe_text())}));
        return false;
    }
    FbReply r = fb.getvar("product");
    if (!r.ok() || r.text != m500_guess::kLoaderProduct) {
        std::string text = r.ok() ? "product " + r.text : fb_reply_text(r);
        io_.log.line("m500 fastboot " + text);
        w = r.ok() || r.status == FbStatus::Fail ? m5_stop("loader", fill(kM500NotLoader, {journal_shown(text)}))
                                                 : m5_fb_fail(fb, "the product read", r);
        return false;
    }
    r = fb.getvar("serialno");
    if (!r.ok() || r.text.empty()) {
        w = r.ok() ? fail("No serial number was read from the player's bootloader.")
                   : m5_fb_fail(fb, "the serial number read", r);
        return false;
    }
    if (!serial_.empty() && lower(r.text) != lower(serial_)) {
        show(Gate::Same, {journal_shown(r.text), io_.ui.start_over(want_ == "install")});
        w = again();
        return false;
    }
    drop(Gate::Same);
    if (m5_.bound)
        return true;
    if (serial_.empty()) {
        std::string key = std::string(kM500Prefix) + lower(r.text), bad;
        std::string path = path_join(unit_dir(io_.data, key), kJournalFile);
        Journal old;
        bool known = unit_key_ok(key) && file_exists(path) && !is_link(path) && old.open(path, bad, false) &&
                     !old.kept("model").empty();
        if (!known)
            io_.log.line("m500 fastboot: no record of this player with its model read" +
                         (bad.empty() ? std::string() : " (" + bad + ")"));
        if (!known && want_ != "m500-restore") {
            w = told(Outcome::Stopped, "not_seen", fill(kM500NotSeen, {io_.ui.restore_hiby(false)}), state_name());
            return false;
        }
        for (size_t i = 0; !known && i < std::size(kParts); i++) {
            uint64_t size = 0;
            FbReply p = fb.getvar(std::string("partition-size:") + kParts[i] + "_a");
            if (p.ok() && fb_number(trimmed(p.text), size) && size == m500_guess::kPartSizes[i])
                continue;
            if (m5_cut(fb, w))
                return false;
            std::string text = std::string(kParts[i]) + " " + (p.ok() ? p.text : fb_reply_text(p));
            io_.log.line("m500 fastboot: another player's partitions, " + text);
            w = m5_stop("loader", fill(kM500NotLoader, {journal_shown(text)}));
            return false;
        }
        serial_ = r.text;
        m5_.model = known ? old.kept("model") : std::string(m500_guess::kLoaderProduct);
    }
    return m5_bind(s, w);
}

bool Flow::m5_bind(const Seen& s, Step& w)
{
    std::string key = std::string(kM500Prefix) + lower(serial_);
    if (bound_ && key != key_) {
        io_.log.line("m500 the serial number read is not this run's player's");
        w = told(Outcome::Stopped, "other_unit", kM500OtherUnit, state_name());
        return false;
    }
    io_.log.add_key(serial_);
    if (!bound_ && !bind(key, w))
        return false;
    std::string base = base_folder(), bad;
    if (!base.empty() && holds_other(base, key_, &bad)) {
        const char* held = flow_wrote() ? kFolderOther : kA30OtherFolder;
        w = told(Outcome::Stopped, "folder", refusal(base, held, "m500 ", bad), state_name());
        return false;
    }
    if (!begin(s, "", w))
        return false;
    if (!j_.add("run", run_id_ + " " + unix_text())) {
        w = journal_failed();
        return false;
    }
    dx_label("serial", serial_);
    dx_label("model", m5_.model);
    if (j_.broken()) {
        w = journal_failed();
        return false;
    }
    if (!a105_unit(w))
        return false;
    m5_.bound = true;
    return true;
}

void Flow::m5_mode(bool android)
{
    std::string open = j_.flow_open() ? j_.flow() : "", last = j_.flow();
    if (want_ == "m500-restore") {
        if (open == "m500-restore")
            kind_ = open;
        else
            start_flow("m500-restore");
        return;
    }
    bool wrote = journal_broken(j_) || (!open.empty() && j_.has("write"));
    bool sent = !open.empty() && (j_.has("rootfs_inode") || j_.has("pushed") || j_.has("apply"));
    bool back = android && (wrote || sent);
    if (!back && last == "m500-install" && (wrote || open == last) &&
        head_word(j_.get("release")) == m5_.rel.sha_hex) {
        kind_ = last;
        return;
    }
    std::string inode = !back && open == "m500-install" ? j_.get("rootfs_inode") : "";
    if (back || !open.empty())
        j_.add("stop", back ? "rolled_back android" : "stale");
    start_flow("m500-install");
    if (!inode.empty())
        j_.add("rootfs_inode", inode);
}

bool Flow::m5_battery(Adb* a, bool android, Step& w)
{
    if (m5_.battery)
        return true;
    if (!a) {
        if (!flow_has(j_, "asked", "battery")) {
            if (!io_.ui.ask(Ask::Battery, fill(kDX160BatteryAsk, {std::to_string(kBatteryMin)}))) {
                w = m5_stop("battery", kA30Charge);
                return false;
            }
            if (!j_.add("asked", "battery")) {
                w = journal_failed();
                return false;
            }
        }
        m5_.battery = true;
        return true;
    }
    std::string out, level;
    int rc = -1;
    std::string cmd = android ? "dumpsys battery" : std::string("cat ") + kM500Battery;
    bool ran = sh(*a, cmd, out, rc) && rc == 0;
    for (const std::string& l : lines_of(out)) {
        std::string t = trimmed(l);
        if (!android && level.empty())
            level = t;
        if (android && t.rfind("level:", 0) == 0)
            level = trimmed(t.substr(6));
    }
    if (!battery_ok(ran ? battery_level(level) : -1, cmd + ": " + (ran ? level : "exit " + std::to_string(rc)), w))
        return false;
    m5_.battery = true;
    return true;
}

bool Flow::m5_asks(Adb* a, bool android, Step& w)
{
    if (!m5_battery(a, android, w))
        return false;
    if (kind_ == "m500-restore")
        return m5_restore_asks(w);
    if (kind_ != "m500-install" || !j_.get("rootfs_inode").empty() || flow_has(j_, "asked", "erase"))
        return true;
    std::string ch = j_.get("choices");
    if (ch.empty()) {
        Choices c;
        c.folder = folder_;
        c.m500 = true;
        std::vector<std::string> notes;
        if (!android)
            notes.push_back(kDX160NoFiles);
        if (!io_.ui.choose(c, notes)) {
            w = cancelled();
            return false;
        }
        std::string chosen = c.folder.empty() ? "" : absolute_path(c.folder);
        io_.log.add_folder(chosen.empty() ? c.folder : chosen);
        if (!c.folder.empty() && chosen.empty()) {
            w = stop("folder", fill(kFolderNoPath, {c.folder, upper_first(io_.ui.other_folder(true))}));
            return false;
        }
        std::string bad;
        if (!chosen.empty() && holds_other(chosen, key_, &bad)) {
            w = stop("folder", refusal(chosen, kA30OtherFolder, "m500 ", bad));
            return false;
        }
        if (!chosen.empty() && chosen != absolute_path(folder_)) {
            folder_ = chosen;
            j_.set_folder(folder_);
        }
        if (file_exists(path_join(folder_, "internal.txt"))) {
            std::string sub = utc_stamp(io_.clock.unix_s());
            j_.add("backup_sub", sub);
            folder_ = path_join(folder_, sub);
        }
        j_.add("choices", std::string(c.internal && android ? "on" : "off") + " none");
        w = j_.broken() ? journal_failed() : now();
        return false;
    }
    bool internal = ch.rfind("on ", 0) == 0;
    if (internal && !android && !j_.has("internal")) {
        note(kDX160NoFiles);
        j_.add("choices", "off none");
        internal = false;
    }
    if (!j_.has("space")) {
        if (internal && !walked_) {
            wait_line("Reading the player's internal storage.");
            if (!walk_internal(*a, w))
                return false;
        }
        uint64_t need = kSpaceSpare + (internal ? total_bytes(walk_) : 0);
        bool read = false;
        std::string why;
        if (!space_gate(need, read, why)) {
            std::string other = upper_first(io_.ui.other_folder(true));
            w = read ? again(kSpaceMs) : stop("folder", fill(kA30RoomFirst, {folder_, why, other}));
            return false;
        }
        j_.add("space", "ok");
    }
    if (!a105_unit(w))
        return false;
    if (internal && !j_.has("internal")) {
        Step c = copy_internal(*a);
        if (c.kind != 1) {
            w = c;
            return false;
        }
    }
    if (!j_.has("internal"))
        j_.add("internal", "skip");
    std::string about = fw_note(j_.kept("fw"), android || m5_.home);
    if (!io_.ui.ask(Ask::Erase, about + (internal ? kM500EraseAsk : kM500EraseNoFiles))) {
        w = cancelled();
        return false;
    }
    j_.add("asked", "erase");
    if (j_.broken()) {
        w = journal_failed();
        return false;
    }
    return true;
}

bool Flow::m5_restore_asks(Step& w)
{
    if (!flow_has(j_, "asked", "restore")) {
        std::string text = fill(kM500RestoreAsk, {journal_shown(serial_)}), top, sub, copy;
        for (const auto& l : j_.lines()) {
            if (l.first == "flow")
                sub.clear();
            if (l.first == "folder")
                top = l.second;
            if (l.first == "backup_sub")
                sub = l.second;
            if (l.first == "internal" && l.second.rfind("done", 0) == 0)
                copy = path_join(sub.empty() ? top : path_join(top, sub), "internal");
        }
        if (!copy.empty())
            text += " " + fill(kDX160CopyBack, {copy});
        if (!io_.ui.ask(Ask::Restore, text)) {
            w = cancelled();
            return false;
        }
        j_.add("asked", "restore");
    }
    if (j_.broken()) {
        w = journal_failed();
        return false;
    }
    return true;
}

Flow::Step Flow::m5_stop(const std::string& code, const std::string& text)
{
    return flow_wrote() ? told(Outcome::Stopped, code, text, state_name()) : stop(code, text);
}

Flow::Step Flow::m5_android(const Seen& s)
{
    Adb a(usb_, io_.clock, io_.log);
    Step w;
    if (!adb_up(s, a, w, true))
        return w;
    bool unread = serial_unread(s.dev);
    if ((!m5_.props || (unread && !m5_.bound)) && !m5_props(a, s, w))
        return w;
    if (unread && m5_.bound && !adb_ours(a, s, w))
        return w;
    if (!m5_.bound && !m5_bind(s, w))
        return w;
    m5_.idle.clear();
    if (!j_.get("idle_slot").empty())
        j_.add("idle_slot");
    dx_label("fw", m5_.read_fw);
    dx_label("android_slot", m5_.slot);
    M5Slots k = slots_of(j_);
    int ran = slot_index(m5_.slot);
    if (ran >= 0 && (k.hiby != ran || !k.seen || k.live >= 0 || k.touched || k.ran))
        j_.add("hiby_slot", slot_letter(ran));
    if (j_.broken())
        return journal_failed();
    if (kind_ == "m500-restore")
        return j_.add("done", unix_text()) ? done("done", kM500StateHiby) : journal_failed();
    if (flow_wrote())
        return told(Outcome::Failed, "not_started", kM500InAndroid, state_name());
    if (!m5_asks(&a, true, w))
        return w;
    return m5_enter(a, s);
}

bool Flow::m5_driver(Step& w)
{
    if (!io_.m500_inf || !m5_.inf.empty())
        return true;
    m5_.inf = io_.m500_inf();
    if (!m5_.inf.empty()) {
        drop(Gate::Driver);
        return true;
    }
    UsbDevice d;
    d.vid = kGoogleVid;
    d.pid = m500_guess::kFastbootPids[0];
    d.ifaces.push_back({0, 0xff, 0x42, 0x03});
    m5_.staged = true;
    no_driver(d);
    w = again(kPollMs);
    return false;
}

bool Flow::m5_idle(Adb& a, const Seen& s, Step& w)
{
    int other = 1 - slot_index(m5_.slot), rc = -1;
    if (other > 1)
        return true;
    std::string map, log, letter = slot_letter(other), fw;
    bool ran = a.run("lpdump --slot=" + std::to_string(other) + " 2>&1", map, rc, kMapMs, kMapCap);
    bool held = ran && rc == 0 && map_fw(map, letter, fw);
    if (ran)
        ran = a.run("logcat -d -s update_engine > /dev/null && echo read && logcat -d -s update_engine | "
                    "grep -e 'not cleaning up' -e 'state: Initiated'; true",
                    log, rc, kMapMs, kMapCap);
    if (!ran && a.restarted()) {
        w = session_lost(s);
        return false;
    }
    if (!ran && lost()) {
        w = reconnect();
        return false;
    }
    std::vector<std::string> l = lines_of(ran ? log : "");
    bool read = !l.empty() && trimmed(l[0]) == "read", open = l.size() > 1;
    std::string said = open ? l[1].substr(std::min(l[1].find("update_engine"), l[1].size())) : "";
    for (const std::string& x : lines_of(held ? "" : map))
        io_.log.line("m500 map " + journal_shown(trimmed(x)));
    io_.log.line("m500 slot " + letter + " holds the sizes of HiBy " + (held ? fw : "no known version") +
                 ", update log " +
                 (!read ? "did not read" : open ? journal_shown(said) : "names no open update"));
    bool idle = held && fw_number(fw) < fw_number(m5_.read_fw) && read && !open;
    m5_.idle = idle ? letter : "";
    if (j_.get("idle_slot") == m5_.idle || j_.add("idle_slot", m5_.idle))
        return true;
    w = journal_failed();
    return false;
}

Flow::Step Flow::m5_enter(Adb& a, const Seen& s)
{
    Step w;
    if (!m5_driver(w))
        return w;
    std::string out;
    int rc = -1;
    if (!m5_.init.empty() && !sh(a, "true", out, rc))
        return a.restarted() ? session_lost(s) : fail("funeOS on the player did not answer (" + a.error() + ").");
    if (!j_.has("to_fastboot")) {
        if (!j_.add("to_fastboot"))
            return journal_failed();
        if (first_install(j_, kind_))
            note(kM500Restarts);
    }
    if (m5_.init.empty() && kind_ == "m500-install" && !m5_idle(a, s, w))
        return w;
    lock_owner_.clear();
    if (!m5_.init.empty())
        charger_on(a, io_.log);
    a.reboot_bootloader();
    m5_.left_at = io_.clock.now_ms() + 1;
    gate_ = Gate::None;
    wait_line(first_install(j_, kind_) ? kM500Restart1 : kToLoader);
    return again();
}

Flow::Step Flow::m5_fastboot(const Seen& s)
{
    Fastboot fb(usb_, io_.clock, io_.log);
    uint64_t need = 0;
    for (const char* n : kEntries)
        if (const UptEntry* x = m5_.rel.entry(n))
            need = std::max<uint64_t>(need, x->size);
    UsbError e = fb.open(s.dev, false, serial_, kFbM500, need);
    if ((e == UsbError::Pipe || e == UsbError::Io) && m5_.cuts < kM500CutsMax)
        return reconnect();
    if (e != UsbError::Ok)
        return open_failed(e, s.dev, fb.open_step());
    opened();
    Step w;
    if (!m5_fb_ours(fb, s, w)) {
        fb.close();
        return w;
    }
    FbReply u = fb.getvar("unlocked");
    if (!u.ok())
        return m5_fb_fail(fb, fb_what("getvar:unlocked", ""), u);
    if (u.text != "yes") {
        fb.close();
        return m5_stop("locked", kind_ == "m500-restore" ? kM500LockedRestore : kM500Locked);
    }
    FbReply c = fb.getvar("current-slot");
    if (!c.ok())
        return m5_fb_fail(fb, fb_what("getvar:current-slot", ""), c);
    int slot = slot_index(c.text);
    if (slot < 0) {
        fb.close();
        io_.log.line("m500 fastboot current-slot '" + journal_shown(c.text) + "'");
        return fail(fill(kM500NotLoader, {"'" + journal_shown(c.text) + "'"}));
    }
    int to = -1;
    if (!m5_slots(fb, slot, to, w)) {
        fb.close();
        return w;
    }
    FbReply o = fb.unlock_ability();
    if (!o.ok() && o.status != FbStatus::Fail)
        return m5_fb_fail(fb, fb_what("flashing get_unlock_ability", ""), o);
    if (!o.ok() && lower(o.text).find("unknown command") != std::string::npos) {
        io_.log.line("m500 the bootloader of slot " + slot_letter(slot) + " takes no writes");
        std::string text = m5_.home && kind_ == "m500-install" ? kM500UpdateFirst
                           : kind_ == "m500-restore"           ? kM500OldRestore
                                                               : kM500OldLoader;
        if (text != kM500UpdateFirst && m5_reads(fb, "slot-successful:" + slot_letter(slot)) != "yes")
            text += std::string(" ") + kM500FallBack;
        w = m5_stop("old_loader", text);
        fb.reboot();
        fb.close();
        return w;
    }
    if (!m5_asks(nullptr, false, w)) {
        fb.close();
        return w;
    }
    return kind_ == "m500-restore" ? m5_restore(fb, to) : m5_write(fb, to);
}

std::string Flow::m5_reads(Fastboot& fb, const std::string& var)
{
    FbReply r = fb.getvar(var);
    io_.log.line("m500 getvar " + var + " " + (r.ok() ? "'" + journal_shown(r.text) + "'" : fb_reply_text(r)));
    return r.ok() ? r.text : "";
}

bool Flow::m5_cut(Fastboot& fb, Step& w)
{
    if (!lost() && !fb.tainted())
        return false;
    FbReply r;
    r.status = fb.tainted() ? fb.fault().status : FbStatus::Usb;
    r.usb = fb.tainted() ? fb.fault().usb : UsbError::NoDevice;
    w = m5_fb_fail(fb, fb.tainted() ? fb_what(fb.fault().cmd, "") : "the boot state read", r);
    return true;
}

bool Flow::m5_put_in(int slot) const
{
    return slots_of(j_).put == slot || j_.kept("fb_slot") == slot_letter(slot);
}

bool Flow::m5_spent(Fastboot& fb, int slot)
{
    return m5_put_in(slot) && m5_reads(fb, "slot-unbootable:" + slot_letter(slot)) == "yes" &&
           m5_reads(fb, "slot-retry-count:" + slot_letter(slot)) == "0";
}

bool Flow::m5_whole(Fastboot& fb, int slot)
{
    return m5_reads(fb, "slot-successful:" + slot_letter(slot)) == "yes" &&
           m5_reads(fb, "slot-unbootable:" + slot_letter(slot)) == "no";
}

bool Flow::m5_hiby(Fastboot& fb, int slot)
{
    if (m5_reads(fb, "slot-successful:" + slot_letter(slot)) != "yes")
        return false;
    std::string starts = m5_reads(fb, "slot-retry-count:" + slot_letter(slot));
    return starts.size() == 1 && starts[0] >= '0' && starts[0] < kOwnStarts[0];
}

int Flow::m5_signs(Fastboot& fb, int slot)
{
    std::string here = slot_letter(slot), other = slot_letter(1 - slot);
    bool whole = m5_whole(fb, 1 - slot);
    if (m5_reads(fb, "slot-successful:" + here) == "yes") {
        if (m5_reads(fb, "slot-retry-count:" + here) != kOwnStarts)
            return slot;
        return whole ? 1 - slot : m5_reads(fb, "slot-unbootable:" + other) == "yes" ? slot : -1;
    }
    bool hiby = whole && m5_reads(fb, "slot-retry-count:" + other) != kOwnStarts &&
                m5_reads(fb, "snapshot-update-status") == "none";
    return hiby ? 1 - slot : -1;
}

bool Flow::m5_home(Fastboot& fb, int slot, const M5Slots& k, bool live, int& to, Step& w)
{
    to = k.hiby;
    bool record = k.hiby == slot || live;
    if (!record)
        to = m5_signs(fb, slot);
    bool none =
        to < 0 || (record && !k.seen && to != slot && m5_reads(fb, "slot-successful:" + slot_letter(to)) != "yes");
    bool stay = to == slot && !(record && (k.touched || (k.ran && m5_spent(fb, 1 - slot))));
    if (m5_cut(fb, w))
        return false;
    if (none) {
        w = m5_stop("no_hiby", to < 0 ? kM500NotFound : kM500NoHiby);
        fb.reboot();
        return false;
    }
    if (stay) {
        fb.reboot();
        w = j_.add("done", unix_text()) ? done("done", kM500StateHiby) : journal_failed();
        return false;
    }
    m5_.home = to == slot;
    if (record || j_.add("hiby_slot", slot_letter(to) + " inferred"))
        return true;
    w = journal_failed();
    return false;
}

bool Flow::m5_slots(Fastboot& fb, int slot, int& to, Step& w)
{
    M5Slots k = slots_of(j_);
    std::string here = slot_letter(slot);
    int android = slot_index(m5_.slot);
    const bool read = k.hiby >= 0 && (android == k.hiby || m5_.runs == 1 - k.hiby);
    if (kind_ == "m500-restore" && k.hiby >= 0 && !read && !flow_wrote() && !unswitched(j_, 1 - k.hiby) &&
        !m5_hiby(fb, k.hiby) && m5_hiby(fb, 1 - k.hiby) && m5_reads(fb, "snapshot-update-status") == "none") {
        io_.log.line("m500 the record names slot " + slot_letter(k.hiby) + " HiBy's, the player does not");
        k = M5Slots();
    }
    bool live = k.live == slot && k.hiby == 1 - slot &&
                (m5_.runs == slot || m5_reads(fb, "slot-successful:" + here) != "yes" ||
                 m5_reads(fb, "slot-retry-count:" + here) == kOwnStarts);
    if (m5_cut(fb, w))
        return false;
    if (kind_ == "m500-restore")
        return m5_home(fb, slot, k, live, to, w);
    if (k.hiby < 0 || (android != k.hiby && k.hiby != slot && (!live || m5_hiby(fb, slot)))) {
        w = m5_stop("not_seen", fill(kM500NotSeen, {io_.ui.restore_hiby(false)}));
        return false;
    }
    to = 1 - k.hiby;
    m5_.home = k.hiby == slot;
    std::string there = slot_letter(to);
    std::string fw = j_.kept("fw");
    if (m5_.home && !fw_fits(fw)) {
        w = fw.empty() ? m5_stop("not_seen", fill(kM500NotSeen, {io_.ui.restore_hiby(false)}))
                       : m5_stop("old_firmware", fw_text(fw));
        fb.reboot();
        return false;
    }
    const char *code = "", *text = nullptr;
    const bool idle = m5_.home && (m5_.idle == there || (flow_wrote() && j_.get("idle_slot") == there));
    const std::string snapshot = m5_reads(fb, "snapshot-update-status");
    if ((!m5_.home && !live) || snapshot != "none" ||
        (!live && !idle && m5_reads(fb, "slot-unbootable:" + there) != "no" && !m5_spent(fb, to))) {
        code = "updating";
        text = snapshot == "merging" ? kM500Merging : kM500Updating;
    } else if (!live && !m5_put_in(to) && m5_reads(fb, "slot-successful:" + there) != "yes" &&
               !(idle && m5_reads(fb, "slot-unbootable:" + there) == "yes")) {
        code = "one_system";
        text = kM500UpdateFirst;
    } else if (m5_.home && m5_reads(fb, "slot-successful:" + here) != "yes") {
        code = "first_start";
        text = kM500FirstStart;
    }
    const bool sure = text || read || m5_hiby(fb, k.hiby);
    if (m5_cut(fb, w))
        return false;
    if (text) {
        w = m5_stop(code, text);
        fb.reboot();
        return false;
    }
    if (!sure) {
        io_.log.line("m500 the player does not confirm that HiBy's firmware is in slot " + slot_letter(k.hiby));
        w = m5_stop("not_seen", fill(kM500NotSeen, {io_.ui.restore_hiby(false)}));
        return false;
    }
    bool stale = m5_.home && !j_.get("rootfs_inode").empty();
    if ((!stale || j_.add("rootfs_inode")) && (j_.get("fb_slot") == there || j_.add("fb_slot", there)))
        return true;
    w = journal_failed();
    return false;
}

Flow::Step Flow::m5_fb_fail(Fastboot& fb, const std::string& what, const FbReply& r)
{
    fb.close();
    std::string text = fb_reply_text(r), back = io_.ui.restore_hiby(false);
    bool wrote = flow_wrote();
    io_.log.line("m500 fastboot " + what + ": " + text);
    if (lost() || (r.status == FbStatus::Usb && m5_.cuts < kM500CutsMax))
        return reconnect();
    if (r.ok())
        return told(Outcome::Failed, "answer", fill(kM500Answer, {what, journal_shown(r.text)}), state_name());
    bool writes = what.rfind("the write of ", 0) == 0 || what.rfind("the erase of ", 0) == 0 ||
                  what.rfind("the switch to slot ", 0) == 0;
    std::string step = !writes ? kM500Reading : kind_ == "m500-restore" ? kM500WritingHiby : kM500WritingFuneos;
    if (r.status == FbStatus::Fail)
        return told(Outcome::Failed, "refused",
                    wrote ? fill(kM500RefusedCut, {step, journal_shown(r.text), back})
                          : fill(kM500Refused, {step, journal_shown(r.text)}),
                    state_name());
    return told(Outcome::Failed, "fastboot",
                wrote ? fill(kM500UsbCut, {what, text, back}) : fill(kM500Usb, {what, text}), state_name());
}

bool Flow::m5_fits(Fastboot& fb, const std::vector<std::string>& parts, const std::vector<uint64_t>& sizes, Step& w)
{
    for (size_t i = 0; i < parts.size(); i++) {
        FbReply r = fb.getvar("partition-size:" + parts[i]);
        uint64_t room = 0;
        if (!r.ok() || !fb_number(trimmed(r.text), room)) {
            w = m5_fb_fail(fb, fb_what("getvar:partition-size:" + parts[i], parts[i]), r);
            return false;
        }
        if (sizes[i] <= room && sizes[i] <= fb.download_cap())
            continue;
        io_.log.line("m500 " + parts[i] + ": " + std::to_string(sizes[i]) + " bytes, the partition holds " +
                     std::to_string(room) + ", one transfer takes " + std::to_string(fb.download_cap()));
        fb.close();
        w = m5_stop("too_big", kM500TooBig);
        return false;
    }
    return true;
}

bool Flow::m5_put(Fastboot& fb, const std::string& part, const std::vector<uint8_t>& data, const std::string& sha,
                  Step& w)
{
    if (!j_.add("write", part + " begin " + sha)) {
        fb.close();
        w = journal_failed();
        return false;
    }
    FbReply r = fb.flash(part, data.data(), data.size());
    if (!r.ok()) {
        w = m5_fb_fail(fb, fb_what("flash:" + part, part), r);
        return false;
    }
    if (!j_.add("write", part + " ok " + sha)) {
        fb.close();
        w = journal_failed();
        return false;
    }
    io_.log.line("m500 " + part + " written, " + std::to_string(data.size()) + " bytes");
    return true;
}

bool Flow::m5_erase(Fastboot& fb, const std::string& part, Step& w)
{
    wait_line(kM500Erasing);
    if (!j_.add("write", part + " begin erase")) {
        fb.close();
        w = journal_failed();
        return false;
    }
    FbReply r = fb.erase(part);
    if (!r.ok()) {
        w = m5_fb_fail(fb, fb_what("erase:" + part, part), r);
        return false;
    }
    if (!j_.add("write", part + " ok erase")) {
        fb.close();
        w = journal_failed();
        return false;
    }
    io_.log.line("m500 " + part + " erased");
    return true;
}

bool Flow::m5_clear(Fastboot& fb, const std::string& part, Step& w)
{
    return m5_erase(fb, part, w) && m5_put(fb, part, std::vector<uint8_t>(kFormatMarkLen, 0), "blank", w);
}

bool Flow::m5_mark(Fastboot& fb, Step& w)
{
    std::string was = flow_write(j_, kUserdata);
    bool booted =
        (m5_.home && !m5_.wiped) || (j_.later("reboot", "write") && !j_.has("pushed") && !j_.has("apply"));
    if (was == "ok mark" && !booted)
        return true;
    if ((was != "ok erase" || booted) && (!m5_clear(fb, kMetadata, w) || !m5_erase(fb, kUserdata, w)))
        return false;
    m5_.wiped = true;
    std::vector<uint8_t> block(kFormatMarkLen, 0);
    std::string text = std::string(kFormatMark) + " " + slot_letter(slots_of(j_).hiby);
    memcpy(block.data(), text.data(), text.size());
    return m5_put(fb, kUserdata, block, "mark", w);
}

bool Flow::m5_blank(Fastboot& fb, Step& w)
{
    if (!m5_.wiped && (!m5_clear(fb, kMetadata, w) || !m5_clear(fb, kUserdata, w)))
        return false;
    m5_.wiped = true;
    return true;
}

Flow::Step Flow::m5_write(Fastboot& fb, int slot)
{
    if (io_.ui.cancelled() && !flow_wrote()) {
        fb.close();
        return cancelled();
    }
    std::vector<std::string> parts;
    std::vector<uint64_t> sizes;
    std::vector<const UptEntry*> entries;
    for (size_t i = 0; i < std::size(kParts); i++) {
        const UptEntry* e = m5_.rel.entry(kEntries[i]);
        if (!e) {
            fb.close();
            return told(Outcome::Failed, "release",
                        fill(kA30ReleaseBad, {m5_.rel.upt, std::string("no entry ") + kEntries[i], rerun_word()}),
                        state_name());
        }
        parts.push_back(slot_part(kParts[i], slot));
        sizes.push_back(e->size);
        entries.push_back(e);
    }
    Step w;
    if (!m5_fits(fb, parts, sizes, w))
        return w;
    for (size_t i = 0; i < parts.size(); i++) {
        std::string sha = hex(entries[i]->sha, sizeof entries[i]->sha);
        if (flow_write(j_, parts[i]) == "ok " + sha)
            continue;
        std::vector<uint8_t> data;
        std::string why = entry_read(m5_.rel, *entries[i], data);
        if (!why.empty()) {
            fb.close();
            return told(Outcome::Failed, "release", fill(kA30ReleaseBad, {m5_.rel.upt, why, rerun_word()}),
                        state_name());
        }
        wait_line(fill(kM500Writing, {std::to_string(i + 1), std::to_string(parts.size())}));
        if (!m5_put(fb, parts[i], data, sha, w))
            return w;
    }
    if (j_.get("rootfs_inode").empty() && !m5_mark(fb, w))
        return w;
    return m5_leave(fb, slot);
}

Flow::Step Flow::m5_restore(Fastboot& fb, int slot)
{
    Step w;
    if (!m5_blank(fb, w))
        return w;
    std::string other = slot_letter(1 - slot);
    if (m5_spent(fb, 1 - slot)) {
        FbReply r = fb.set_active(other);
        if (!r.ok())
            return m5_fb_fail(fb, fb_what("set_active:" + other, ""), r);
    }
    return m5_leave(fb, slot);
}

Flow::Step Flow::m5_leave(Fastboot& fb, int slot)
{
    if (!j_.add("switch", slot_letter(slot))) {
        fb.close();
        return journal_failed();
    }
    FbReply r = fb.set_active(slot_letter(slot));
    if (!r.ok())
        return m5_fb_fail(fb, fb_what("set_active:" + slot_letter(slot), ""), r);
    std::string id = fb.id();
    r = fb.reboot();
    fb.close();
    if (!r.ok()) {
        nap(kTickMs);
        if (!gone(id, 0, UnitKind::M500Fastboot))
            return m5_fb_fail(fb, "the restart", r);
    }
    lost_at_ = usb_.lost;
    if (!j_.add("reboot", "fastboot"))
        return journal_failed();
    if (!gone(id, kLeaveMs, UnitKind::M500Fastboot))
        return told(Outcome::Failed, "restart", fill(kM500NoRestart, {rerun_word()}), state_name());
    lost_at_ = usb_.lost;
    m5_.boot_at = io_.clock.now_ms() + 1;
    m5_.wait = kind_ == "m500-restore"      ? fill(kDX160Restarting, {"Android"})
               : funeos_kept(j_)          ? fill(kDX160Restarting, {"funeOS"})
               : first_install(j_, kind_) ? kM500Restart2
                                          : kM500Preparing;
    wait_line(m5_.wait);
    return again();
}

Flow::Step Flow::m5_init(const Seen& s)
{
    Adb a(usb_, io_.clock, io_.log);
    Step w;
    if (!adb_up(s, a, w, false))
        return w;
    Stage st = stage_of(a);
    if (!st.read)
        return a.restarted() ? session_lost(s) : fail("funeOS on the player did not answer (" + a.error() + ").");
    if (!m5_.bound)
        reads_.push_back(std::string("m500 start ") + (st.start ? "yes" : "no") + " window " +
                         (st.window ? "yes" : "no") + (st.start ? " board " + st.board : std::string()));
    if (st.start && !st.board_why.empty()) {
        io_.log.line(std::string("m500 ") + kM500BoardFile + " not read: " + journal_shown(st.board_why));
        return fail(std::string("funeOS on the player could not read ") + kM500BoardFile + " (" +
                    journal_shown(st.board_why) + ").");
    }
    if (st.start && st.board != "m500") {
        show(Gate::NotM500);
        return again(kPollMs);
    }
    m5_.fune = st.start;
    m5_.inode = st.inode;
    if (st.start) {
        a.close();
        return m5_funeos(s);
    }
    if (!m5_ours(a, s, w))
        return w;
    if (kind_ == "m500-restore")
        return m5_back(a, s);
    std::string out;
    int rc = -1;
    if (!sh(a, kM500Ready, out, rc))
        return a.restarted() ? session_lost(s) : fail("funeOS on the player did not answer (" + a.error() + ").");
    if (trimmed(out) != "ready")
        return bounded_wait("m500_ready", kReadyMs, first_install(j_, kind_) ? kM500Restart2 : kM500Preparing,
                            kM500NotReady);
    wait_done("m500_ready");
    if (!m5_battery(nullptr, false, w))
        return w;
    if (m5_armed(a))
        return m5_restart(a, s);
    int slot = slot_index(j_.get("fb_slot"));
    for (size_t i = 0; kind_ == "m500-install" && i < std::size(kParts); i++) {
        const UptEntry* e = m5_.rel.entry(kEntries[i]);
        std::string part = slot_part(kParts[i], slot), sha = e ? hex(e->sha, sizeof e->sha) : "";
        if (!e || part.empty())
            continue;
        if (flow_write(j_, part).empty()) {
            io_.log.line("m500 " + part + " has no write line in this flow, not read back");
            continue;
        }
        wait_line(kM500Verifying);
        if (!sh(a, fill(m500_guess::kPartSha, {std::to_string(e->size), part}), out, rc,
                adb_rate_ms(kAdbMsgMs, e->size)))
            return a.restarted() ? session_lost(s) : fail("funeOS on the player did not answer (" + a.error() + ").");
        std::string got = head_word(trimmed(out));
        if (rc == 0 && got == sha)
            continue;
        io_.log.line("m500 " + part + " reads " + (rc == 0 ? journal_shown(got) : "exit " + std::to_string(rc)) +
                     ", written " + sha);
        return told(Outcome::Failed, "readback", fill(kM500ReadBack, {upper_first(io_.ui.restore_hiby(false))}),
                    state_name());
    }
    return m5_push(a, s);
}

Flow::Step Flow::m5_funeos(const Seen& s)
{
    Adb a(usb_, io_.clock, io_.log);
    Step w;
    if (!adb_up(s, a, w, false))
        return w;
    if (!m5_ours(a, s, w))
        return w;
    bool restore = kind_ == "m500-restore";
    std::string seq = sh_text(a, "cat " + quoted(kM500Seq));
    uint64_t run = 0;
    bool have = fb_number(seq, run);
    if (!restore && j_.has("apply") && have && run == m5_.rel.seq && swapped(j_, m5_.inode)) {
        bool restarts = kind_ == "m500-install" && window_off(a, io_.log);
        if (restarts && !gone(s.dev.id, kLeaveMs, s.kind))
            io_.log.line("m500 the player did not restart after the install window closed");
        if (!j_.add("seen", "funeos") || !j_.add("done", unix_text()))
            return journal_failed();
        return done("done", fill(!restarts                  ? kA30StartedVersion
                                 : first_install(j_, kind_) ? kM500Restart4
                                                            : kM500StartedRestart,
                                 {m5_.rel.version}));
    }
    if (!restore && !have)
        return bounded_wait("m500_seq", kSeqMs, "funeOS is starting.",
                            "funeOS on the player did not report its version in 40 s.");
    wait_done("m500_seq");
    if (!restore && !own_read_ && !j_.has("apply") &&
        !own_version(funeos_read(a, kM500Rootfs), m5_.rel, "", true, w))
        return w;
    if (!unit_lock(a, w))
        return w;
    Step r;
    if (restore)
        r = m5_back(a, s);
    else
        r = !m5_battery(&a, false, w) ? w : m5_armed(a) ? m5_restart(a, s) : m5_push(a, s);
    if (r.kind == 2 && !lock_owner_.empty())
        unit_unlock(a);
    return r;
}

Flow::Step Flow::m5_back(Adb& a, const Seen& s)
{
    Step w;
    std::string to = slot_letter(slots_of(j_).hiby), out;
    int rc = -1;
    if (!sh(a, std::string(kM500SlotTool) + " ready " + to + " 2>&1", out, rc))
        return a.restarted() ? session_lost(s) : fail("funeOS on the player did not answer (" + a.error() + ").");
    io_.log.line("m500 slot " + to + ": " + journal_shown(trimmed(out)));
    if (rc != 0 && out.find("not a system that started") != std::string::npos)
        return m5_stop("no_hiby", kM500NoHiby);
    if (!m5_asks(&a, false, w))
        return w;
    return m5_enter(a, s);
}

Flow::Step Flow::m5_push(Adb& a, const Seen& s)
{
    const M500Release& r = m5_.rel;
    const std::string dir = kM500UpdateDir, apply = dir + "/apply";
    const std::string names[2] = {dir + "/" + kM500Board.file, dir + "/" + kM500Board.sig};
    const std::string files[2] = {r.upt, r.sig};
    const int count = r.sig.empty() ? 1 : 2;
    uint64_t sizes[2] = {r.size, 0};
    if (count == 2 && !file_size(r.sig, sizes[1]))
        return fail(r.sig + " did not read.");
    Step w;
    if (sig_missing(a, r, kM500Board, kM500Seq, w))
        return w;
    auto pulled = [&](bool failed) {
        return lost() || (failed && m5_left(kPulledMs));
    };
    std::string sig_sha = sha256_file(r.sig), out, why;
    int rc = -1;
    link_power_off(a, io_.log);
    std::string cmd = "mkdir -p " + quoted(dir) + " && chmod 700 " + quoted(dir) + " && rm -f " + quoted(apply) + " " +
                      quoted(apply + ".tmp") + " " + quoted(dir + "/result") + " " + quoted(dir + "/result.seen") +
                      " " + quoted(dir + "/tries") + " " + quoted(dir + "/tries.tmp");
    for (const std::string& n : names)
        cmd += " " + quoted(n) + " " + quoted(n + ".part");
    M5Slots k = slots_of(j_);
    if (k.hiby >= 0 && k.seen) {
        std::string f = quoted(kM500HibySlot), t = quoted(std::string(kM500HibySlot) + ".tmp"),
                    letter = slot_letter(k.hiby);
        cmd += " && { [ \"$(cat " + f + " 2> /dev/null)\" = " + letter + " ] || (umask 077 && echo " + letter + " > " +
               t + " && mv " + t + " " + f + "); }";
    }
    bool ran = sh(a, cmd + " && df -Pk " + quoted(dir), out, rc);
    std::vector<std::string> rows = lines_of(out);
    std::istringstream last(rows.empty() ? "" : rows.back());
    std::string fs, blocks, used, avail;
    uint64_t kb = 0;
    if (!ran || rc != 0 || !(last >> fs >> blocks >> used >> avail) || !fb_number(avail, kb))
        return pulled(!ran) ? reconnect()
                            : fail("The free space on the player did not read (" +
                                   (!ran ? a.error() : "exit " + std::to_string(rc)) + ").");
    const UptEntry* tree = r.entry("rootfs");
    if (!tree)
        return told(Outcome::Failed, "release", fill(kA30ReleaseBad, {r.upt, "no entry rootfs", rerun_word()}),
                    state_name());
    uint64_t total = sizes[0] + sizes[1], need = total + kM500UnpackFactor * tree->size, done = 0, said = 0;
    if (kb * 1024 < need)
        return m5_stop("player_space", fill(kM500Room, {mb(need), mb(kb * 1024)}));
    uint64_t ino = 0;
    if (m5_.fune && !fb_number(m5_.inode, ino))
        return m5_stop("copy", fill(kM500NotCopied, {"the rootfs inode did not read", io_.ui.retry(true)}));
    if (m5_.fune && !j_.add("rootfs_inode", m5_.inode))
        return journal_failed();
    auto tick = [&](const char* words) {
        uint64_t t = io_.clock.now_ms() + 1;
        if (said && t - said < kTickMs && done != total)
            return;
        said = t;
        wait_line(fill(words, {mb(done), mb(total)}));
    };
    const std::string parts[2] = {names[0] + ".part", names[1] + ".part"}, shas[2] = {r.sha_hex, sig_sha};
    why = send_files(a, parts, files, count, 0600, kChunk, [&](uint64_t n) {
        done += n;
        tick(kM500Copying);
    });
    done = said = 0;
    if (why.empty())
        why = check_files(a, parts, sizes, shas, count, [&](uint64_t n) {
            done += n;
            tick(kM500Checking);
        });
    if (pulled(!why.empty()))
        return reconnect();
    if (!why.empty() && io_.ui.cancelled())
        return cancelled();
    if (!why.empty())
        return m5_stop("copy", fill(kM500NotCopied, {why, io_.ui.retry(true)}));
    cmd = move_files(parts, names, count);
    ran = sh(a, cmd, out, rc);
    if (ran && rc == 0 && !j_.add("pushed", r.sha_hex))
        return journal_failed();
    if (ran && rc == 0) {
        std::string rec = m5_record();
        cmd = "umask 077 && printf '%s\\n' " + quoted(rec) + " > " + quoted(apply + ".tmp") + " && sync && mv " +
              quoted(apply + ".tmp") + " " + quoted(apply) + " && sync";
        ran = sh(a, cmd, out, rc);
    }
    if (pulled(!ran))
        return reconnect();
    if (!ran && io_.ui.cancelled())
        return cancelled();
    if (!ran || rc != 0)
        return m5_stop("copy", fill(kM500NotCopied, {!ran ? a.error() : "exit " + std::to_string(rc),
                                                      io_.ui.retry(true)}));
    if (!j_.add("apply", std::to_string(r.seq) + " " + r.sha_hex))
        return journal_failed();
    return m5_restart(a, s);
}

std::string Flow::m5_record() const
{
    return "apply " + std::to_string(m5_.rel.seq) + " " + m5_.rel.sha_hex +
           (io_.version_pick == VersionPick::None ? "" : " older");
}

bool Flow::m5_armed(Adb& a)
{
    std::string rec = m5_record();
    if (j_.get("pushed") != m5_.rel.sha_hex ||
        j_.get("apply") != std::to_string(m5_.rel.seq) + " " + m5_.rel.sha_hex)
        return false;
    std::string dir = kM500UpdateDir;
    std::string held = sh_text(a, "rm -f " + quoted(dir + "/result") + " " + quoted(dir + "/result.seen") + " " +
                                      quoted(dir + "/tries") + " " + quoted(dir + "/tries.tmp") + " && cat " +
                                      quoted(dir + "/apply"));
    SyncStat st;
    bool there = held == rec && a.sync_start() && a.stat(dir + "/" + kM500Board.file, st) &&
                 (st.mode & 0170000) == 0100000 && st.size == (uint32_t)m5_.rel.size;
    a.sync_end();
    io_.log.line(std::string("m500 the player ") + (there ? "holds" : "does not hold") +
                 " this release's file and record");
    return there;
}

Flow::Step Flow::m5_restart(Adb& a, const Seen& s)
{
    lock_owner_.clear();
    if (!j_.add("reboot", "apply"))
        return journal_failed();
    charger_on(a, io_.log);
    m5_.boot_id = m5_.fune ? sh_text(a, "cat " + quoted(kM500BootId)) : "";
    m5_.wait = first_install(j_, kind_) ? std::string(kM500Restart3) : std::string(kInstalling) + " " + kA30CableIn;
    bool left = false;
    if (m5_.fune) {
        wait_line(m5_.wait);
        orderly_restart(a, io_.log);
        if (!j_.add("waits"))
            return journal_failed();
        lost_at_ = usb_.lost;
        std::string held;
        for (uint64_t t = 0; !left && held.empty() && t < kOrderlyMs; t += kPollMs) {
            left = gone(s.dev.id, kPollMs, s.kind);
            held = left ? "" : sh_text(a, "cat " + quoted(kM500Held));
            left = left || lost();
        }
        if (!held.empty())
            io_.log.line("m500 the player did not restart: " + journal_shown(held));
    } else {
        a.reboot();
        lost_at_ = usb_.lost;
        left = gone(s.dev.id, kLeaveMs, s.kind);
    }
    if (!left)
        return j_.add("waits") ? told(Outcome::Failed, "restart", fill(kM500NoRestart, {rerun_word()}), state_name())
                               : journal_failed();
    lost_at_ = usb_.lost;
    m5_.boot_at = io_.clock.now_ms() + 1;
    wait_line(m5_.wait);
    return again();
}

bool Flow::m5_late() const
{
    return j_.get("reboot") == "apply" && first_install(j_, kind_) &&
           io_.clock.now_ms() + 1 - m5_.boot_at >= kSetupShownMs;
}

Flow::Step Flow::m5_boot(const Seen& s)
{
    bool restore = kind_ == "m500-restore", applied = j_.get("reboot") == "apply";
    bool over = io_.clock.now_ms() + 1 - m5_.boot_at >= (restore   ? kBackBoundMs
                                                             : applied ? kApplyBoundMs
                                                                       : kBootBoundMs);
    std::string seen = seen_word(s.kind);
    if (!restore && applied && seen == "init")
        return m5_check(s, over);
    if (!restore && !applied && seen == "init") {
        m5_.boot_at = 0;
        return j_.add("seen", seen) ? m5_init(s) : journal_failed();
    }
    if (seen.empty() && !over) {
        wait_line(m5_late() ? kM500SetupShown : m5_.wait);
        return again();
    }
    m5_.boot_at = 0;
    if (seen.empty())
        seen = "none";
    if (!j_.add("seen", seen))
        return journal_failed();
    std::string back = upper_first(io_.ui.restore_hiby(restore));
    if (restore && (seen == "android" || seen == "none"))
        return j_.add("done", unix_text()) ? done("done", kM500Restored) : journal_failed();
    if (restore)
        return told(Outcome::Failed, "not_started", fill(kDX160RestoreNotStarted, {back}), state_name());
    if (applied && seen == "none" && !m5_.boot_id.empty() && !j_.add("reboot", "apply"))
        return journal_failed();
    if (applied && seen == "none")
        return told(Outcome::Stopped, "not_confirmed", fill(kM500SeqUnread, {rerun_word()}), state_name());
    if (!applied && seen == "none" && funeos_kept(j_))
        return told(Outcome::Stopped, "not_confirmed",
                    fill(kM500NotBack, {rerun_word(), io_.ui.restore_hiby(false)}), state_name());
    if (applied && !j_.add("apply_failed", "part"))
        return journal_failed();
    const char* text = seen == "android" ? kM500InAndroid : seen == "fastboot" ? kM500BackInLoader : kM500NoStart;
    return told(Outcome::Failed, "not_started", fill(text, {text == kM500NoStart ? io_.ui.restore_hiby(false) : back}),
                state_name());
}

Flow::Step Flow::m5_check(const Seen& s, bool over)
{
    std::string back = upper_first(io_.ui.restore_hiby(false)), word = seen_word(s.kind);
    if (!s.dev.iface(0xff, 0x42, 0x01)) {
        if (!over && m5_late()) {
            wait_line(kM500SetupShown);
            return again(kPollMs);
        }
        if (!over) {
            show(Gate::M500Adb, {kM500FuneosAdb});
            return again(kPollMs);
        }
        m5_.boot_at = 0;
        io_.log.line("m500 after the apply: no adb, seq unread");
        if (!m5_.boot_id.empty() && !j_.add("reboot", "apply"))
            return journal_failed();
        if (!j_.add("seen", word))
            return journal_failed();
        return told(Outcome::Stopped, "not_confirmed", fill(kM500SeqUnread, {rerun_word()}), state_name());
    }
    Adb a(usb_, io_.clock, io_.log);
    Step w;
    if (!adb_up(s, a, w, false))
        return w;
    std::string now_boot = m5_.boot_id.empty() ? "" : sh_text(a, "cat " + quoted(kM500BootId));
    if (!m5_.boot_id.empty() && now_boot == m5_.boot_id) {
        std::string held = sh_text(a, "cat " + quoted(kM500Held));
        if (held.empty() && !over) {
            wait_line(m5_.wait);
            return again(kPollMs);
        }
        m5_.boot_at = 0;
        io_.log.line("m500 the player did not restart: " +
                     (held.empty() ? std::string("no record") : journal_shown(held)));
        return told(Outcome::Failed, "restart", fill(kM500NoRestart, {rerun_word()}), state_name());
    }
    if (!m5_.boot_id.empty() && !now_boot.empty()) {
        m5_.boot_id.clear();
        if (!j_.add("reboot", "apply"))
            return journal_failed();
    }
    if (!m5_ours(a, s, w))
        return w;
    Stage st = stage_of(a);
    if (!st.read)
        return lost() ? reconnect() : session_lost(s);
    word = st.start ? "funeos" : word;
    std::string dir = kM500UpdateDir, seq = st.start ? sh_text(a, "cat " + quoted(kM500Seq)) : "";
    std::string result =
        sh_text(a, "cat " + quoted(dir + "/result") + " 2> /dev/null || cat " + quoted(dir + "/result.seen"));
    std::string held = sh_text(a, "cat " + quoted(dir + "/apply"));
    uint64_t n = 0;
    bool have = fb_number(seq, n), good = have && n == m5_.rel.seq && swapped(j_, st.inode);
    bool restarts = good && kind_ == "m500-install" && window_off(a, io_.log);
    a.close();
    if (restarts && !gone(s.dev.id, kLeaveMs, s.kind))
        io_.log.line("m500 the player did not restart after the install window closed");
    if (good) {
        m5_.boot_at = 0;
        if (!j_.add("seen", word) || !j_.add("done", unix_text()))
            return journal_failed();
        return done("done", fill(!restarts                  ? kA30StartedVersion
                                 : first_install(j_, kind_) ? kM500Restart4
                                                            : kM500StartedRestart,
                                 {m5_.rel.version}));
    }
    std::string failed =
        head_word(result) == "fail" ? head_word(result.substr(std::min<size_t>(result.size(), 5))) : "";
    if (failed.empty() && !have && !over) {
        wait_line(m5_.wait);
        return again(kPollMs);
    }
    if (lost() || m5_left(kPollMs))
        return reconnect();
    m5_.boot_at = 0;
    io_.log.line("m500 after the apply: start " + std::string(st.start ? "yes" : "no") + ", window " +
                 (st.window ? "yes" : "no") + ", seq " + (seq.empty() ? std::string("unread") : journal_shown(seq)) +
                 ", result " + (result.empty() ? std::string("none") : journal_shown(result)) + ", apply " +
                 (held.empty() ? std::string("none") : journal_shown(held)));
    if (!j_.add("seen", word))
        return journal_failed();
    if (!held.empty() && !j_.add("waits"))
        return journal_failed();
    std::string state = held.empty() ? "" : state_name();
    if (held.empty() && !j_.add("apply_failed", st.start ? "funeos" : "part"))
        return journal_failed();
    if (held.empty())
        state = st.start ? kM500StateEarlier : state_name();
    if (failed == "part" || failed == "tries")
        return told(Outcome::Failed, "apply",
                    fill(kM500ApplyRetry, {failed == "part" ? kM500WhyTwice : kM500WhyTries, rerun_word(),
                                           io_.ui.restore_hiby(false)}),
                    state);
    std::string why = apply_why(failed);
    if (st.start) {
        std::string hiby = io_.ui.restore_hiby(false);
        return told(Outcome::Failed, why.empty() ? "not_applied" : "apply",
                    why.empty() ? fill(kM500NotUpdated, {rerun_word(), hiby})
                                : fill(kM500ApplyRetry, {why, rerun_word(), hiby}),
                    state);
    }
    return told(Outcome::Failed, why.empty() ? "not_applied" : "apply",
                why.empty() ? fill(kM500NotApplied, {back}) : fill(kM500ApplyFailed, {why, back}), state);
}

std::string Flow::m5_state() const
{
    bool restore = j_.flow() == "m500-restore";
    if (j_.has("done"))
        return restore ? kM500StateHiby : kA30StateFuneos;
    if (restore && (journal_broken(j_) || j_.has("write")))
        return kM500StateBack;
    bool again = j_.get("reboot") == "apply" && j_.later("reboot", "apply_failed");
    bool failed = j_.later("apply_failed", "apply") && !again;
    if (j_.has("apply") && !failed && !erased_since(j_, "apply"))
        return j_.later("reboot", "apply") && !j_.later("waits", "reboot") ? kM500StateRestarted : kM500StateCopied;
    if (failed && j_.get("apply_failed") == "funeos" && !j_.later("write", "apply_failed"))
        return kA30StateFuneos;
    if (failed || journal_broken(j_) || j_.has("write")) {
        std::string u = flow_write(j_, kUserdata);
        return u == "ok erase" || u == "ok mark" ? kM500StatePart : kM500StateWritten;
    }
    return "Nothing on the player was changed.";
}

}
