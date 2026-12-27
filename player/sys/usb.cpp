#include "usb.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

#include "../board/board.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/cards.h"
#include "../lib/util.h"

namespace fd {

namespace {

bool exists(const std::string& p) { return access(p.c_str(), F_OK) == 0; }

bool root_file(const std::string& p)
{
    struct stat st;
    return lstat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == 0;
}

const char* uac_fn() { return *board::kUacFunction ? board::kUacFunction : nullptr; }

const char* uac_word(bool adb)
{
    static const std::string bare(board::kUacFunction, strcspn(board::kUacFunction, "."));
    static const std::string both = bare + ",adb";
    return (adb ? both : bare).c_str();
}

const char* functions_of(UsbMode m, bool adb = true)
{
    bool droid = board::kernel().gadget == board::Gadget::AndroidUsb;
    if (!adb)
        return m == UsbMode::Audio ? uac_word(false)
               : m == UsbMode::Mtp ? (droid ? "mtp" : "ffs.mtp")
               : m == UsbMode::Web ? "ncm"
                                   : "mass_storage";
    return m == UsbMode::Audio ? uac_word(true)
           : m == UsbMode::Charge ? "adb"
           : m == UsbMode::Mtp    ? (droid ? "mtp,adb" : "ffs.mtp,adb")
           : m == UsbMode::Web    ? "ncm,adb"
                                  : "mass_storage,adb";
}

const std::vector<std::pair<const char*, const char*>> kStorageAttrs = {{"lun.0/removable", "1"}, {"lun.0/ro", "0"}};
const std::vector<std::pair<const char*, const char*>> kVendorAttrs = {
    {"c_chmask", "0x03"}, {"c_ssize", "2"}, {"c_srate", "48000"}};
const std::vector<std::pair<const char*, const char*>> kUac2Attrs = {
    {"p_chmask", "0"}, {"c_chmask", "0x03"}, {"c_ssize", "4"}, {"c_srate", "44100,48000,88200,96000,176400,192000"},
    {"c_sync", "async"}, {"c_hs_bint", "3"}, {"req_number", "8"}, {"fb_max", "1"}, {"c_mute_present", "0"},
    {"c_volume_present", "0"}};
const std::vector<std::pair<const char*, const char*>> kBaseIds = {
    {"idVendor", "0x18d1"}, {"idProduct", "0xd002"}, {"bDeviceClass", "0"}, {"bDeviceSubClass", "0"},
    {"bDeviceProtocol", "0"}, {"strings/0x409/manufacturer", board::kUsbMaker},
    {"strings/0x409/product", board::kDeviceName}};
constexpr bool kModeRole = board::kUsbHost && !*board::kUsbRole;
constexpr bool kSonyUac = board::kUacKind == board::UacKind::Sony;
constexpr const char* kGuard = "funeos_uac";
constexpr int kUacOrder = 5;
constexpr int64_t kBridgeAgainMs = 1000, kBridgeCableMs = 2500, kBridgeEnterMs = 8000, kBridgeReadMs = 3000;
constexpr int kBridgeReads = 4;
constexpr long kUacPages = 512;
const std::vector<std::pair<const char*, const char*>> kAudioIds = {
    {"idVendor", kSonyUac ? "0x054c" : "0x22e1"}, {"idProduct", kSonyUac ? "0x0b8c" : "0xf008"},
    {"bDeviceClass", "239"}, {"bDeviceSubClass", "2"}, {"bDeviceProtocol", "1"},
    {"strings/0x409/manufacturer", board::kUsbMaker},
    {"strings/0x409/product", board::kDeviceName}};
const std::vector<std::pair<const char*, const char*>> kMtpIds = {
    {"idVendor", "0x18d1"}, {"idProduct", "0x4ee2"}, {"bDeviceClass", "0"}, {"bDeviceSubClass", "0"},
    {"bDeviceProtocol", "0"}, {"strings/0x409/manufacturer", board::kUsbMaker},
    {"strings/0x409/product", board::kDeviceName}};
const std::vector<std::pair<const char*, const char*>> kWebIds = {
    {"idVendor", "0x18d1"}, {"idProduct", "0x4eec"}, {"bDeviceClass", "239"}, {"bDeviceSubClass", "2"},
    {"bDeviceProtocol", "1"}, {"strings/0x409/manufacturer", board::kUsbMaker},
    {"strings/0x409/product", board::kDeviceName}};

const std::vector<std::pair<const char*, const char*>>& ids_of(UsbMode m)
{
    return m == UsbMode::Audio ? kAudioIds : m == UsbMode::Mtp ? kMtpIds : m == UsbMode::Web ? kWebIds : kBaseIds;
}

const std::vector<std::pair<const char*, const char*>>& attrs_of(UsbMode m)
{
    return m != UsbMode::Audio                       ? kStorageAttrs
           : board::kUacKind == board::UacKind::Uac2 ? kUac2Attrs
                                                     : kVendorAttrs;
}

const char* id_of(UsbMode m, const char* key)
{
    for (const auto& a : ids_of(m))
        if (strcmp(a.first, key) == 0)
            return a.second;
    return "";
}

const char* fn_of(UsbMode m, bool adb)
{
    if (m == UsbMode::Mtp)
        return "ffs.mtp";
    if (m == UsbMode::Audio)
        return uac_fn();
    if (m == UsbMode::Web)
        return "ncm.usb0";
    return m == UsbMode::Charge && adb ? nullptr : "mass_storage.0";
}

std::atomic<bool> g_web_listed{false};

std::string inquiry_of()
{
    std::string v = board::kUsbMaker, p = board::kDeviceName;
    v.resize(8, ' ');
    p.resize(16, ' ');
    return v + p + "    ";
}

constexpr bool any_configfs()
{
    for (const board::Kernel& k : board::kKernels)
        if (k.gadget == board::Gadget::Configfs)
            return true;
    return false;
}

}

static_assert(!any_configfs() || board::kUsbOnline[0],
              "a configfs board needs kUsbOnline: an unbound UDC's state is no cable signal");
static_assert(!board::kUsbDac || board::kUacKind != board::UacKind::None,
              "kUsbDac needs an audio gadget function or a bridge");
static_assert((board::kUacKind == board::UacKind::None || board::kDacBridge) == (*board::kUacFunction == '\0'),
              "kUacFunction names the function of kUacKind");

bool usb_web_listed() { return board::usb_web() && g_web_listed.load(); }

#ifndef FD_ALSA
void usb_web_shot() { g_web_listed = true; }
#endif

std::string usb_mac(const std::string& id, const char* attr)
{
    uint64_t h = hash64(id, hash64(attr));
    char s[18];
    snprintf(s, sizeof s, "%02x:%02x:%02x:%02x:%02x:%02x", ((unsigned)(h >> 40) & 0xfc) | 0x02,
             (unsigned)(h >> 32) & 0xff, (unsigned)(h >> 24) & 0xff, (unsigned)(h >> 16) & 0xff,
             (unsigned)(h >> 8) & 0xff, (unsigned)h & 0xff);
    return s;
}

UsbPaths UsbPaths::at(const std::string& root, const std::string& run_dir, const std::string& dev_dir)
{
    UsbPaths p;
    p.gadget = root + board::kernel().gadget_path;
    p.udc = root + "/sys/class/udc";
    p.session = run_dir + "/funeos.usb";
    p.charge = dev_dir + "/charge";
    p.start_ok = root + "/tmp/funeos/start.ok";
    p.start_ok_old = root + "/tmp/start.ok";
    p.feedback = root + "/sys/class/uac_sa/uac_sa/dynamic_feedback";
    p.inquiry = root + board::kernel().gadget_inquiry;
    p.ffs = root + "/dev/usb-ffs/adb";
    p.proc = root + "/proc";
    p.script = *board::kAdbScript ? root + board::kAdbScript : "";
    p.fail = run_dir + "/funeos.fail";
    p.role = *board::kUsbRole ? root + board::kUsbRole : kModeRole ? root + board::kUsbRoleRead : "";
    p.role_set = kModeRole ? root + board::kUsbRoleSet : p.role;
    p.composite = *board::kUsbComposite ? root + board::kUsbComposite : "";
    p.ntb = root + "/sys/module/usb_f_ncm/parameters/ntb_bounds";
    p.guard = root + "/lib/modules/funeos-uac.ko";
    p.guard_up = root + "/sys/module/" + kGuard;
    p.uac_card = root + "/proc/asound/UAC2Gadget";
    p.vm = root + "/proc/sys/vm/";
    p.buddyinfo = root + "/proc/buddyinfo";
    p.module = *board::kUsbWebModule ? root + board::kUsbWebModule : "";
    p.params = root + kUsbWebParams;
    p.bridge_mode = root + board::kCodecSys + "/" + board::kBridgeNode;
    return p;
}

Usb::Usb(const UsbPaths& p, SdMachine& sd, SysOps& ops, Mtp* mtp)
    : p_(p), sd_(sd), ops_(ops), mtp_(board::mtp() && board::kUsbCleared ? mtp : nullptr),
      row_(board::kUsbCleared ? UsbMode::Storage : UsbMode::Charge)
{
    if (board::usb_web())
        g_web_listed = *board::kUsbWebModule ? exists(p_.module) : trim(read_small(p_.ntb)) == "Y";
    if (!kUsbWebKept && answer() == "web")
        ::unlink(p_.session.c_str());
    if (board::kAdbAtStart)
        debug_ = want_debug_ = exists(p_.ffs + "/ep0");
}

std::string Usb::answer() const { return trim(read_small(p_.session)); }

bool Usb::gadget_ready() const
{
    if (board::kernel().gadget == board::Gadget::AndroidUsb)
        return exists(p_.start_ok) || root_file(p_.start_ok_old);
    if (!board::kAdbToggle && !board::kAdbAtStart)
        return exists(p_.gadget + "/functions/ffs.adb") && bound();
    if (!debug_)
        return exists(p_.gadget + "/configs/c.1");
    return exists(p_.gadget + "/functions/ffs.adb") &&
           (bound() || !exists(p_.gadget + "/configs/c.1/ffs.adb") || exists(p_.ffs + "/ep1"));
}

bool Usb::bound() const { return !trim(read_small(p_.gadget + "/UDC")).empty(); }

bool Usb::live() const
{
    return board::kernel().gadget == board::Gadget::AndroidUsb ? !enable_failed_ : bound();
}

bool Usb::cable_waits() const
{
    return board::kernel().gadget == board::Gadget::Configfs && switch_failed_ && online_ != 1;
}

bool Usb::mtp_left()
{
    bool left = board::kMtp && board::kernel().gadget == board::Gadget::AndroidUsb && mtp_ && mtp_->left();
    if (left && !left_noted_)
        fprintf(stderr, "funeos: usb functions wait, an mtp uid process still runs\n");
    left_noted_ = left;
    return left;
}

bool Usb::functions_wait()
{
    return board::kernel().gadget == board::Gadget::AndroidUsb && (dac_in_ || host_ || mtp_left());
}

void Usb::role(bool again)
{
    if (p_.role.empty() || !exists(p_.role) || script_holds() || (kModeRole && role_noted_ && !again))
        return;
    const char* want = kModeRole ? (host_ ? "1" : "0") : host_ ? "Source" : "Sink";
    std::string w = trim(read_small(p_.role));
    if (w == want && (!again || kModeRole))
        return;
    int e = kModeRole ? ops_.put(p_.role_set, "0") : 0;
    e = e ? e : ops_.put(p_.role_set, kModeRole ? (host_ ? "2" : "1") : want);
    if (kModeRole && !e && trim(read_small(p_.role)) != want)
        e = EIO;
    if (e) {
        if (!role_noted_) {
            fprintf(stderr, "funeos: usb port role %s, %s not written: %s\n", w.c_str(), want, strerror(e));
            fail_record(p_.fail, "usb", "role " + w + " " + strerror(e));
        }
        role_noted_ = true;
        return;
    }
    role_noted_ = false;
    log_event("funeos: usb port role %s, %s written%s\n", w.c_str(), want, again ? " at resume" : "");
}

bool Usb::set_host(bool on)
{
    if (p_.role.empty() || !exists(p_.role))
        return false;
    if (on == host_)
        return true;
    if (kModeRole && on && script_holds())
        return false;
    host_ = on;
    role_noted_ = false;
    role();
    if (!on || !role_noted_)
        return true;
    host_ = false;
    if (kModeRole) {
        ops_.put(p_.role_set, "0");
        ops_.put(p_.role_set, "1");
    } else {
        role();
    }
    return false;
}

void Usb::watchdog()
{
    if (board::kernel().gadget != board::Gadget::Configfs || adb_off_running() || !watch_ || --watch_ > 0 || bound())
        return;
    tries_ = 2;
    fprintf(stderr, "funeos: usb udc unbound after the switch, %s\n", functions_of(target(), debug_));
    if (!switch_recorded_)
        switch_record(std::string("udc unbound after the switch ") + functions_of(target(), debug_) + " down " + links());
    switch_recorded_ = false;
    switch_state(target(), "udc unbound after the switch", true);
}

void Usb::unbound_check()
{
    bool lone = board::kernel().gadget == board::Gadget::Configfs && debug_ && !watch_ && !adb_off_running() &&
                !was_bound_ && exists(p_.gadget + "/configs/c.1/ffs.adb");
    lone_ = lone ? lone_ + 1 : 0;
    if (lone_ == 3) {
        fprintf(stderr, "funeos: usb udc unbound, adb linked, no adbd bind\n");
        switch_record("udc unbound, adb linked, no adbd bind");
    }
}

pid_t Usb::running(const char* comm) const
{
    DIR* d = opendir(p_.proc.c_str());
    if (!d)
        return 0;
    pid_t hit = 0;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9')
            continue;
        if (trim(read_small(p_.proc + "/" + e->d_name + "/comm")) == comm) {
            hit = (pid_t)atoi(e->d_name);
            break;
        }
    }
    closedir(d);
    return hit;
}

void Usb::set_debug(bool on, bool user)
{
    if (!board::kAdbToggle)
        return;
    on = on || held_;
    want_debug_ = on;
    if (user) {
        debug_step();
        return;
    }
    debug_ = on;
    bool droid = board::kernel().gadget == board::Gadget::AndroidUsb;
    bool fn = droid ? trim(read_small(p_.gadget + "/functions")).find("adb") != std::string::npos
                    : exists(p_.gadget + "/functions/ffs.adb"),
         ep0 = exists(p_.ffs + "/ep0");
    bool srv = running("adbserver.sh"), d = running("adbd");
    bool part = fn || exists(p_.gadget + "/configs/c.1/ffs.adb") || ep0 || srv || d;
    adb_down_ = on && !srv && !d;
    off_owed_ = !on && part && bound() && !sd_.lun_empty();
    if (adb_down_)
        fprintf(stderr, "funeos: usb debugging on and no adb daemon\n");
    else if (on && !(fn && (srv || ((ep0 || droid) && d))))
        fprintf(stderr, "funeos: usb debugging on and the adb function not up\n");
    else if (off_owed_)
        log_event("funeos: usb debugging off, adb off waits for the export to end\n");
    else if (!on && part)
        fprintf(stderr, "funeos: usb debugging off and adb parts left\n");
}

void Usb::adb_spawn(const char* verb)
{
    adb_off_ = strcmp(verb, "off") == 0;
    adb_verb_ = verb;
    adb_killed_ = false;
    adb_at_ = ops_.now_ms();
    if (kSonyUac && audio_end_ && current() == UsbMode::Audio)
        audio_end_();
    adb_pid_ = p_.script.empty() ? -1 : ops_.spawn({p_.script, verb}, -1);
    if (adb_pid_ > 0) {
        log_event("funeos: usb adb %s started, pid %d\n", verb, (int)adb_pid_);
        return;
    }
    adb_pid_ = 0;
    fprintf(stderr, "funeos: usb adb %s not started\n", verb);
    if (adb_off_)
        adb_done(-1);
}

void Usb::adb_done(int code)
{
    adb_pid_ = 0;
    log_event("funeos: usb adb %s ended %d\n", adb_verb_, code);
    if (code != 0 && strcmp(adb_verb_, "stop") == 0)
        fprintf(stderr, "funeos: usb adb stop failed %d\n", code);
    if (!adb_off_)
        return;
    bool pending = off_pending_;
    off_pending_ = false;
    if (code != 0) {
        fprintf(stderr, "funeos: usb adb off failed %d\n", code);
        off_retry_ = !debug_ && !off_retried_;
    }
    off_retried_ = false;
    if (pending && !debug_)
        debug_rebind();
}

void Usb::debug_rebind()
{
    if (!board::kUsbCleared || !gadget_ready())
        return;
    rebind_due_ = functions_wait();
    if (rebind_due_)
        return;
    log_event("funeos: usb debugging off, the gadget bound again\n");
    rebind();
}

void Usb::rebind()
{
    UsbMode t = target();
    gadget(t == UsbMode::Mtp ? fallback() : t, true);
    current_ = current();
}

bool Usb::mark_waits()
{
    if (board::kernel().gadget != board::Gadget::AndroidUsb || gadget_ready()) {
        mark_waits_ = false;
        adb_stopped_ = false;
        return false;
    }
    if (!mark_waits_)
        log_event("funeos: usb adb waits, gadget not restored, no %s nor a root owned %s\n", p_.start_ok.c_str(),
                  p_.start_ok_old.c_str());
    mark_waits_ = true;
    adb_down_ = want_debug_;
    if (!want_debug_ && !adb_stopped_) {
        adb_stopped_ = true;
        adb_spawn("stop");
    }
    return true;
}

void Usb::debug_step()
{
    if (!board::kAdbToggle)
        return;
    if (adb_pid_ > 0) {
        int code = 0;
        if (!ops_.reap(adb_pid_, &code)) {
            if (!adb_killed_ && ops_.now_ms() - adb_at_ >= kAdbScriptMs) {
                fprintf(stderr, "funeos: usb adb %s not ended after %lld ms, killed\n", adb_verb_,
                        (long long)kAdbScriptMs);
                ops_.kill_group(adb_pid_);
                adb_killed_ = true;
            }
            return;
        }
        adb_done(code);
        return;
    }
    rebind_due_ = rebind_due_ && !debug_ && current() != UsbMode::Mtp;
    if (rebind_due_ && !off_retry_ && want_debug_ == debug_ && sd_.lun_empty())
        debug_rebind();
    if ((dac_in_ || host_ || bridge_at_ != BridgeAt::Rest) && (off_retry_ || want_debug_ != debug_)) {
        if (!debug_waits_)
            log_event("funeos: usb debug change waits for the usb output to end\n");
        debug_waits_ = true;
        return;
    }
    if (off_retry_ && !debug_ && want_debug_ == debug_) {
        if (mark_waits())
            return;
        off_retry_ = false;
        off_retried_ = true;
        off_pending_ = true;
        adb_spawn("off");
        return;
    }
    if (want_debug_ == debug_) {
        debug_waits_ = false;
        if (mark_waits_ && !debug_)
            adb_down_ = false;
        mark_waits_ = false;
        adb_stopped_ = false;
        return;
    }
    if (current() == UsbMode::Mtp) {
        if (!debug_waits_)
            log_event("funeos: usb debug change waits for mtp\n");
        debug_waits_ = true;
        return;
    }
    if (mark_waits())
        return;
    debug_waits_ = false;
    off_retry_ = false;
    adb_down_ = false;
    off_owed_ = false;
    debug_ = want_debug_;
    tries_ = 0;
    if (debug_) {
        adb_spawn("on");
        return;
    }
    off_pending_ = true;
    adb_spawn("off");
}

void Usb::link_step()
{
    if (!board::kAdbToggle || !board::kUsbCleared || !debug_ || adb_off_running() || tries_ >= 2 || cable_waits() ||
        bridge_at_ != BridgeAt::Rest)
        return;
    std::string c = p_.gadget + "/configs/c.1/";
    if (!exists(p_.gadget + "/functions/ffs.adb") || !exists(p_.ffs + "/ep1") || exists(c + "ffs.adb") ||
        sd_.state() == SdState::Exported || current() == UsbMode::Mtp)
        return;
    log_event("funeos: usb adb function up, linked\n");
    rebind();
}

void Usb::stuck_step()
{
    int64_t now = ops_.now_ms();
    if (configured())
        stuck_done_ = false;
    if (gone_ || online_ != 1 || (state_ != "default" && state_ != "addressed") || !bound()) {
        stuck_ms_ = -1;
        return;
    }
    if (stuck_ms_ < 0)
        stuck_ms_ = now;
    if (stuck_done_ || now - stuck_ms_ < kUsbStuckMs)
        return;
    bool again = board::kUsbCleared && !adb_off_running() && gadget_ready() &&
                 (sd_.lun_empty() || target() == UsbMode::Storage);
    stuck_done_ = true;
    stuck_ms_ = -1;
    fprintf(stderr, "funeos: usb stuck %s %lld s%s\n", state_.c_str(), (long long)(kUsbStuckMs / 1000),
            again ? ", the gadget bound again" : "");
    if (again)
        rebind();
}

std::string Usb::udc_name() const { return udc_name(trim(read_small(p_.gadget + "/UDC"))); }

std::string Usb::udc_name(const std::string& name) const
{
    if (!name.empty())
        return name;
    std::vector<std::string> names;
    if (DIR* d = opendir(p_.udc.c_str())) {
        while (dirent* e = readdir(d))
            if (e->d_name[0] != '.')
                names.push_back(e->d_name);
        closedir(d);
    }
    std::sort(names.begin(), names.end());
    return names.empty() ? "" : names[0];
}

std::string Usb::read_state(bool* up) const
{
    bool droid = board::kernel().gadget == board::Gadget::AndroidUsb;
    std::string u = up || !droid ? trim(read_small(p_.gadget + "/UDC")) : "";
    if (up)
        *up = !u.empty();
    if (bridged())
        return online_ == 0 ? "DISCONNECTED" : "CONFIGURED";
    if (droid)
        return trim(read_small(p_.gadget + "/state"));
    std::string s = trim(read_small(p_.udc + "/" + udc_name(u) + "/state"));
    if (s == "configured" && !p_.composite.empty())
        return trim(read_small(p_.composite));
    return s == "configured" ? "CONFIGURED" : s == "not attached" ? "DISCONNECTED" : s;
}

UsbMode Usb::current() const
{
    if (board::kDacBridge && bridge_at_ == BridgeAt::In)
        return UsbMode::Audio;
    if (board::kernel().gadget == board::Gadget::Configfs) {
        std::string c = p_.gadget + "/configs/c.1/";
        const char* uac = uac_fn();
        return exists(c + "ffs.mtp")          ? UsbMode::Mtp
               : exists(c + "ncm.usb0")       ? UsbMode::Web
               : uac && exists(c + uac)       ? UsbMode::Audio
               : exists(c + "mass_storage.0") ? UsbMode::Storage
                                              : UsbMode::Charge;
    }
    std::string f = trim(read_small(p_.gadget + "/functions"));
    return f.find("mtp") != std::string::npos                         ? UsbMode::Mtp
           : board::usb_web() && f.find("ncm") != std::string::npos && web_bound() ? UsbMode::Web
           : uac_fn() && f.find(uac_word(false)) != std::string::npos ? UsbMode::Audio
           : f.find("mass_storage") != std::string::npos              ? UsbMode::Storage
                                                                      : UsbMode::Charge;
}

void Usb::poll()
{
    state_ = read_state(&was_bound_);
    if (!was_bound_)
        adb_stash_ = false;
    charge_file_ = exists(p_.charge);
    debug_step();
    if (board::kAdbToggle && debug_ && adb_pid_ == 0 && ++adb_polls_ % 5 == 0) {
        std::string c = adb_seen_ > 0 ? trim(read_small(p_.proc + "/" + std::to_string(adb_seen_) + "/comm")) : "";
        if (c != "adbserver.sh" && c != "adbd") {
            adb_seen_ = running("adbserver.sh");
            if (!adb_seen_)
                adb_seen_ = running("adbd");
        }
        adb_down_ = !adb_seen_;
    }
    watchdog();
    unbound_check();
    bool cfs = board::kernel().gadget == board::Gadget::Configfs;
    if (state_ != "DISCONNECTED")
        switch_at_ = -1;
    bool gone = online_ == 0 || (state_ == "DISCONNECTED" && (cfs ? was_bound_ : switch_at_ < 0));
    gone_ = gone ? gone_ + 1 : 0;
    bridge_cable_ = online_ != 1 ? -1 : bridge_cable_ < 0 ? ops_.now_ms() : bridge_cable_;
    host_cfg_ = configured() || (!gone_ && state_ == "suspended" && host_cfg_);
    if (!gone_)
        unplug_error_ = false;
    if (configured() && !plugged_) {
        plugged_ = true;
        if (board::kGadgetLinkBound || !switch_failed_)
            tries_ = 0;
        switch_noted_ = false;
        answer_owed_ = answer() == "storage";
    }
    if (gone_ && dialog_) {
        dialog_ = false;
        ev_.push_back({UsbEvent::DialogClose});
    }
    if (gone_ == 3) {
        stuck_done_ = false;
        unlink(p_.session.c_str());
        plugged_ = mtp_noted_ = storage_failed_ = false;
        mtp_blocked_ = mtp_blocked_ && !board::kGadgetLinkBound;
        answer_owed_ = switch_noted_ = false;
        once_was_.clear();
        if (board::kGadgetLinkBound || !switch_failed_)
            tries_ = 0;
        log_event("funeos: usb disconnected, plug session ends\n");
        if (sd_.state() == SdState::Exported)
            ev_.push_back({UsbEvent::ConfirmClose});
    }
    if (gone_ >= 3) {
        sd_.cancel();
        storage_waits_ = storage_held_ = false;
    }
    if (gone_ >= 3 && sd_.state() == SdState::Exported && !sd_.clearing()) {
        bool was = sd_.clear_refused();
        bool ok = sd_.unexport(true, true) && !sd_.clear_refused();
        if ((!ok || was) && !unplug_error_) {
            unplug_error_ = true;
            ev_.push_back({UsbEvent::Note, SdNote::CardError});
        }
    }
    if ((storage_waits_ || storage_held_) &&
        (storage_failed_ || (tries_ >= 2 && tried_mode_ == UsbMode::Storage))) {
        storage_waits_ = storage_held_ = false;
        fprintf(stderr, "funeos: usb storage wait ended, the switch failed\n");
        if ((row_ != UsbMode::Storage || !once_was_.empty()) && answer() == "storage")
            end_once();
    }
    if (storage_waits_ && !adb_off_running() && !off_retry_ && configured() && current() == UsbMode::Storage) {
        storage_waits_ = false;
        storage(false);
    }
    if (storage_held_ && (offered() || (answer() == "storage" && !job_holds() && listed() &&
                                        current() == UsbMode::Storage))) {
        storage_held_ = false;
        storage(false);
    }
    if (sd_.take_eject() && answer() == "storage")
        end_once();
    if (!storage_waits_ && !storage_held_ && (row_ != UsbMode::Storage || !once_was_.empty()) &&
        answer() == "storage" && !sd_.clearing() && sd_.state() != SdState::Exported &&
        sd_.state() != SdState::Releasing)
        end_once();
    if (answer_owed_ && sd_.state() == SdState::Exported)
        answer_owed_ = false;
    if (names_done() && offered() && !dialog_ && (answer().empty() || answer_owed_)) {
        if (ask_ && !answer_owed_) {
            dialog_ = true;
            ev_.push_back({UsbEvent::Dialog});
        } else {
            answer_owed_ = false;
            storage(false);
        }
    }
    link_step();
    stuck_step();
    mtp_step();
    apply();
    feedback();
    role();
    Look l{state_, online_, was_bound_, current_};
    steady_ = l == look_ ? std::min(steady_ + 1, kUsbSteady) : 0;
    look_ = std::move(l);
}

bool Usb::at_rest(int online) const
{
    if (steady_ < kUsbSteady || online != online_ || !ev_.empty())
        return false;
    if (dialog_ || storage_waits_ || storage_held_ || answer_owed_)
        return false;
    if (dac_in_ || host_ || bridge_waits())
        return false;
    if (watch_ || tries_ || lone_ || rebind_due_ || stuck_ms_ >= 0 || mtp_busy())
        return false;
    if (adb_pid_ > 0 || off_pending_ || off_retry_ || off_owed_ || debug_waits_ || mark_waits_ || want_debug_ != debug_)
        return false;
    return true;
}

UsbMode Usb::effective() const
{
    if (charge_file_)
        return UsbMode::Charge;
    std::string a = plugged_ ? answer() : "";
    if (board::kUsbCleared && a == "storage")
        return UsbMode::Storage;
    if (board::usb_web() && a == "web")
        return UsbMode::Web;
    if (mtp_ && plugged_ && a == "mtp")
        return UsbMode::Mtp;
    if (row_ == UsbMode::Web)
        return UsbMode::Web;
    if (mtp_ && plugged_ && row_ == UsbMode::Mtp)
        return UsbMode::Mtp;
    return row_ == UsbMode::Mtp ? UsbMode::Charge : row_;
}

UsbMode Usb::fallback() const
{
    return mode() == UsbMode::Mtp || mode() == UsbMode::Web ? UsbMode::Charge : mode();
}

UsbMode Usb::target() const
{
    UsbMode e = effective();
    return e == UsbMode::Mtp && mtp_blocked_ ? fallback() : e;
}

std::string Usb::serial() const
{
    if (board::kernel().gadget == board::Gadget::AndroidUsb)
        return trim(read_small(p_.gadget + "/iSerial"));
    return trim(read_small(p_.gadget + "/strings/0x409/serialnumber"));
}

void Usb::mtp_failed(const std::string& why)
{
    mtp_blocked_ = true;
    if (mtp_noted_)
        return;
    mtp_noted_ = true;
    fail_record(p_.fail, "usb", "mtp " + why);
    ev_.push_back({UsbEvent::Note, SdNote::MtpUnavailable});
}

std::string Usb::links() const
{
    std::vector<std::string> names;
    if (DIR* d = opendir((p_.gadget + "/configs/c.1").c_str())) {
        while (dirent* e = readdir(d)) {
            std::string n = e->d_name;
            if (n != "." && n != ".." && n.find('.') != std::string::npos)
                names.push_back(n);
        }
        closedir(d);
    }
    std::sort(names.begin(), names.end());
    std::string out;
    for (const std::string& n : names)
        out += (out.empty() ? "" : ",") + n;
    return out.empty() ? "none" : out;
}

void Usb::mtp_poll()
{
    if (!mtp_)
        return;
    if (mtp_wait_)
        mtp_step();
    std::string c = p_.gadget + "/configs/c.1/";
    bool kick =
        debug_ && was_bound_ && current_ == UsbMode::Mtp && !adb_stash_ && host_cfg_ && exists(c + "ffs.adb");
    mtp_->poll(ops_.now_ms());
    MtpExit x;
    if (!mtp_->take_exit(x))
        return;
    mtp_->unmount();
    bool recorded = false;
    if ((exists(c + "ffs.mtp") || !bound()) && !functions_wait()) {
        UsbMode t = target(), to = t == UsbMode::Mtp ? fallback() : t;
        if (int e = bind_set(to, kick ? Owner::Hook : Owner::Writer)) {
            bool up = bound();
            std::string ls = links();
            switch_record("switch " + std::string(functions_of(to, debug_)) + " " + std::to_string(e) + " bound " +
                          (up ? "1 kept " + ls : "0 kept none down " + ls) + id_note(to));
            recorded = true;
            tried_mode_ = to;
            tries_ = 2;
            storage_failed_ = storage_failed_ || to == UsbMode::Storage;
            switch_state(to, "switch failed after mtp", false);
        }
    }
    mtp_->remove();
    current_ = current();
    watch_ = 3;
    switch_recorded_ = recorded;
    if (!x.expected) {
        fprintf(stderr, "funeos: usb mtp %s, %s until the next plug or pick\n",
                x.ready ? "server exited" : "server did not start", debug_ ? "adb alone" : "charge");
        mtp_failed(x.why);
    }
}

void Usb::mtp_step()
{
    if (!mtp_ || adb_off_running() || script_holds() || bridge_at_ != BridgeAt::Rest)
        return;
    bool waited = mtp_wait_;
    mtp_wait_ = false;
    bool droid = board::kernel().gadget == board::Gadget::AndroidUsb;
    int64_t now = ops_.now_ms();
    UsbMode to = target();
    mtp_over_ = droid && host_ && !mtp_->running() && current_ == UsbMode::Mtp && (mtp_over_ || !mtp_left());
    if (to != UsbMode::Mtp) {
        if (to == UsbMode::Web && web_refusal() && mtp_->running()) {
            if (tries_ < 2)
                gadget(UsbMode::Web, false);
            return;
        }
        if (mtp_->running() && !mtp_->stopping()) {
            mtp_->stop(now, 2000);
        } else if (droid && !mtp_->running() && gadget_ready() && current() == UsbMode::Mtp) {
            if (tried_mode_ != to)
                tries_ = 0;
            if (tries_ < 2 && !functions_wait()) {
                tries_++;
                tried_mode_ = to;
                if (int e = bind_set(to, Owner::Writer)) {
                    switch_record("switch " + std::string(functions_of(to, debug_)) + " " + std::to_string(e) +
                                  " after mtp left");
                    switch_state(to, "switch failed after mtp", false);
                } else {
                    log_event("funeos: usb mtp functions left after umtprd's exit\n");
                }
                current_ = current();
            }
        }
        return;
    }
    SdState s = sd_.state();
    if (!mtp_->running()) {
        if ((mtp_->holding() && !mtp_->area()) || s == SdState::Exported || s == SdState::Formatting ||
            sd_.card_run() || !gadget_ready())
            return;
        if (droid && (adb_pid_ > 0 || functions_wait()))
            return;
        if (mtp_hook_ && !mtp_hook_()) {
            if (!waited)
                mtp_ask_at_ = now;
            if (now - mtp_ask_at_ < kMtpHookMs) {
                mtp_wait_ = true;
                return;
            }
            fprintf(stderr, "funeos: usb mtp start hook not ready after %lld ms, mtp unavailable\n",
                    (long long)(now - mtp_ask_at_));
            mtp_failed("hook " + std::to_string(now - mtp_ask_at_));
            return;
        }
        if (droid) {
            watch_ = 3;
            switch_recorded_ = false;
            int e = bind_mtp();
            current_ = current();
            if (e) {
                fprintf(stderr, "funeos: usb mtp switch failed, %s\n", strerror(e));
                switch_recorded_ = true;
                mtp_failed("switch " + std::string(strerror(e)));
                return;
            }
        }
        log_event("funeos: usb mtp start\n");
        if (int e = mtp_->start(now, serial(), kCardDir)) {
            fprintf(stderr, "funeos: usb mtp unavailable\n");
            mtp_failed(std::string("start ") + strerror(e));
        }
        return;
    }
    if (droid || current() == UsbMode::Mtp || !mtp_->ready() || mtp_->stopping())
        return;
    watch_ = 3;
    switch_recorded_ = false;
    if (int e = bind_mtp()) {
        std::string set = bound() ? links() + " kept" : "udc unbound, " + links();
        fprintf(stderr, "funeos: usb mtp switch failed, %s\n", set.c_str());
        switch_recorded_ = true;
        mtp_->stop(now, 2000);
        mtp_failed("switch " + std::string(strerror(e)) + ", " + set);
    }
    current_ = current();
}

void Usb::mtp_quit(int64_t bound_ms)
{
    std::string c = p_.gadget + "/configs/c.1/";
    if (!mtp_ || (!mtp_->running() && !exists(c + "ffs.mtp")))
        return;
    bool kick =
        debug_ && was_bound_ && current_ == UsbMode::Mtp && !adb_stash_ && host_cfg_ && exists(c + "ffs.adb");
    mtp_->off(bound_ms);
    MtpExit x;
    mtp_->take_exit(x);
    mtp_->unmount();
    if (exists(c + "ffs.mtp") || !bound()) {
        UsbMode t = target();
        int e = bind_set(t == UsbMode::Mtp || t == UsbMode::Web ? fallback() : t, kick ? Owner::Hook : Owner::Writer);
        if (!e || board::kernel().gadget == board::Gadget::Configfs)
            log_event("funeos: usb mtp left for the exit\n");
    }
    mtp_->remove();
}

bool Usb::mtp(bool from_dialog)
{
    state_ = read_state();
    if (!mtp_ || !configured())
        return false;
    if (from_dialog || dialog_ || answer().empty()) {
        dialog_ = storage_waits_ = storage_held_ = false;
        mtp_blocked_ = false;
        write_atomic(p_.session, "mtp\n", 4);
    }
    return true;
}

bool Usb::web(bool from_dialog)
{
    state_ = read_state();
    if (!usb_web_listed() || !configured())
        return false;
    if (from_dialog || dialog_ || answer().empty()) {
        dialog_ = storage_waits_ = storage_held_ = false;
        write_atomic(p_.session, "web\n", 4);
    }
    return true;
}

void Usb::web_quit()
{
    if (dac_in_ || host_)
        return;
    bool droid = board::kernel().gadget == board::Gadget::AndroidUsb;
    if (droid ? current() != UsbMode::Web : !exists(p_.gadget + "/configs/c.1/ncm.usb0"))
        return;
    if (!bind_set(fallback()))
        log_event("funeos: usb web left for the exit\n");
}

int Usb::bind_mtp()
{
    if (board::kernel().gadget == board::Gadget::AndroidUsb)
        return write_set(UsbMode::Mtp, !board::kAdbToggle || debug_, true);
    role();
    return link_set(UsbMode::Mtp, kick_now(), 0);
}

void Usb::set_feedback(bool on)
{
    fb_want_ = on;
    feedback();
}

void Usb::feedback()
{
    if (!board::uac_feedback() || !board::kUsbCleared)
        return;
    if (!exists(p_.feedback) || current() != UsbMode::Audio || !bound()) {
        fb_written_ = -1;
        fb_failed_ = false;
        return;
    }
    int want = fb_want_ ? 1 : 0;
    if (fb_written_ == want || fb_failed_)
        return;
    if (ops_.put(p_.feedback, want ? "1" : "0")) {
        fb_failed_ = true;
        fprintf(stderr, "funeos: usb dac feedback write failed\n");
        return;
    }
    fb_written_ = want;
}

bool Usb::offered() const
{
    SdState s = sd_.state();
    return row_set_ && configured() && mode() == UsbMode::Storage && effective() == UsbMode::Storage &&
           s != SdState::Exported && s != SdState::Formatting && s != SdState::Releasing && s != SdState::Mounting &&
           !sd_.run_busy() && !job_holds() && gadget_ready() && current() == UsbMode::Storage;
}

bool Usb::listed() const
{
    return board::kUsbCleared && row_set_ && configured() && !charge_file_ && !storage_waits_ &&
           sd_.state() != SdState::Exported && sd_.state() != SdState::Releasing && gadget_ready();
}

void Usb::keep_playing()
{
    dialog_ = storage_waits_ = storage_held_ = false;
    write_atomic(p_.session, "keep\n", 5);
}

void Usb::end_once()
{
    std::string a = std::exchange(once_was_, std::string());
    if (a.empty())
        return keep_playing();
    dialog_ = storage_waits_ = storage_held_ = false;
    a += '\n';
    write_atomic(p_.session, a.data(), a.size());
}

void Usb::audio_answer()
{
    dialog_ = storage_waits_ = storage_held_ = false;
    write_atomic(p_.session, "audio\n", 6);
}

bool Usb::storage(bool from_dialog)
{
    if (!board::kUsbCleared)
        return false;
    state_ = read_state();
    bool moved = effective() != UsbMode::Storage;
    if (moved && !listed())
        return false;
    if (moved || from_dialog) {
        SdState s = sd_.state();
        if (s == SdState::Mounting) {
            ev_.push_back({UsbEvent::Note, SdNote::Busy});
            return false;
        }
        if (s != SdState::Mounted && !sd_.unmounted_export())
            return sd_.export_card();
    }
    if ((from_dialog || dialog_ || answer().empty() || moved) && configured()) {
        std::string a = answer();
        if (moved)
            once_was_ = a == "mtp" || a == "web" ? a : std::string();
        else if (a != "storage")
            once_was_.clear();
        dialog_ = false;
        write_atomic(p_.session, "storage\n", 8);
    }
    if (!configured() || effective() != UsbMode::Storage || !gadget_ready())
        return false;
    if (sd_.state() == SdState::Exported)
        return true;
    if (job_holds()) {
        if (!storage_held_ || from_dialog) {
            log_event("funeos: usb storage waits, a card or update job runs\n");
            ev_.push_back({UsbEvent::Note, SdNote::StorageWaits});
        }
        if (!storage_held_) {
            storage_failed_ = false;
            tries_ = 0;
        }
        storage_held_ = true;
        return true;
    }
    bool once = moved || storage_waits_;
    if (adb_off_running() || off_retry_ || (once && current() != UsbMode::Storage)) {
        if (!storage_waits_) {
            log_event(once && current() != UsbMode::Storage ? "funeos: usb storage waits for the storage set\n"
                                                            : "funeos: usb storage waits for adb off\n");
            storage_failed_ = false;
            tries_ = 0;
        }
        storage_waits_ = true;
        return true;
    }
    if (current() != UsbMode::Storage) {
        fprintf(stderr, "funeos: usb storage refused, mass storage not linked\n");
        ev_.push_back({UsbEvent::Note, SdNote::ExportFailed});
        return false;
    }
    return sd_.export_card();
}

bool Usb::set_row(UsbMode m, bool user, bool ask, UsbMode pick, bool back)
{
    if (m != UsbMode::Storage && sd_.state() == SdState::Exported)
        return false;
    bool once = back && pick != UsbMode::Mtp && pick != UsbMode::Web && answer() == "storage" &&
                (storage_waits_ || storage_held_);
    if (user && !once) {
        std::string a = answer();
        bool store = m == UsbMode::Storage && row_ != UsbMode::Audio && sd_.state() != SdState::Exported &&
                     sd_.state() != SdState::Releasing;
        bool plug = a == "storage" || a == "mtp" || a == "web";
        if (store && (plug || a == "keep"))
            unlink(p_.session.c_str());
        else if (plug)
            keep_playing();
        if (pick == UsbMode::Mtp || pick == UsbMode::Web)
            state_ = read_state();
        if (pick == UsbMode::Mtp && mtp_ && configured()) {
            dialog_ = false;
            write_atomic(p_.session, "mtp\n", 4);
        } else if (pick == UsbMode::Web && usb_web_listed() && configured()) {
            dialog_ = false;
            write_atomic(p_.session, "web\n", 4);
        }
        once_was_.clear();
        tries_ = 0;
        mtp_blocked_ = false;
        answer_owed_ = storage_waits_ = storage_held_ = false;
    }
    failed_ = switch_failed_ = false;
    bridge_new();
    row_ = board::kUsbCleared ? m : UsbMode::Charge;
    ask_ = ask;
    row_set_ = true;
    if (row_ != UsbMode::Storage && !once) {
        sd_.cancel();
        storage_waits_ = storage_held_ = false;
    }
    apply();
    return true;
}

void Usb::preset(UsbMode m)
{
    UsbMode r = m == UsbMode::Prompt ? UsbMode::Storage : m;
    if (r != UsbMode::Storage && sd_.state() == SdState::Exported)
        return;
    row_ = board::kUsbCleared ? r : UsbMode::Charge;
    ask_ = m == UsbMode::Prompt;
    row_set_ = true;
}

bool Usb::leave(UsbLeave why)
{
    storage_waits_ = storage_held_ = false;
    if (sd_.state() == SdState::Exported && !sd_.unexport(why != UsbLeave::PowerOff, false))
        return false;
    answer_owed_ = false;
    if (answer() == "storage") {
        if (why == UsbLeave::Charge || why == UsbLeave::Mtp || why == UsbLeave::Web || why == UsbLeave::Audio)
            once_was_.clear();
        end_once();
    }
    if (why == UsbLeave::Charge) {
        row_ = UsbMode::Charge;
        apply();
    } else if (why == UsbLeave::Mtp || why == UsbLeave::Web) {
        row_ = why == UsbLeave::Mtp ? UsbMode::Mtp : UsbMode::Web;
        mtp_blocked_ = false;
        failed_ = switch_failed_ = false;
        tries_ = 0;
        apply();
    }
    return true;
}

void Usb::inquiry(const std::string& path)
{
    int e = exists(path) ? ops_.put(path, inquiry_of()) : ENOENT;
    if (e && !inquiry_noted_) {
        inquiry_noted_ = true;
        fprintf(stderr, "funeos: usb inquiry not written\n");
    }
}

bool Usb::names_done()
{
    if (board::kernel().gadget != board::Gadget::AndroidUsb)
        return true;
    if (!names_ && gadget_ready())
        names_ = trim(read_small(p_.gadget + "/iProduct")) == board::kDeviceName;
    return names_;
}

int Usb::guard(bool on)
{
    if (!kSonyUac || (!on && !exists(p_.guard_up)))
        return 0;
    int e = on ? ops_.insmod(p_.guard, "") : ops_.rmmod(kGuard);
    if (on && e == EEXIST)
        e = 0;
    if (e)
        fprintf(stderr, "funeos: usb audio guard not %s: %s\n", on ? "loaded" : "removed", strerror(e));
    return e;
}

void Usb::uac_room()
{
    if (!kSonyUac)
        return;
    std::string s = read_small(p_.buddyinfo);
    size_t at = s.find("Normal");
    if (at == std::string::npos)
        return;
    const char* c = s.c_str() + at + strlen("Normal");
    char* end = nullptr;
    long pages = 0;
    for (int order = 0; order <= 10; order++, c = end) {
        long n = strtol(c, &end, 10);
        pages += order >= kUacOrder ? n << order : 0;
    }
    if (pages >= kUacPages)
        return;
    if (ops_.put(p_.vm + "drop_caches", "1") || ops_.put(p_.vm + "compact_memory", "1"))
        fprintf(stderr, "funeos: usb audio memory not compacted\n");
    else
        log_event("funeos: usb audio memory compacted, %ld pages in large blocks before\n", pages);
}

bool Usb::web_bound() const { return trim(read_small(p_.params + "/bound")) == "Y"; }

int Usb::web_load()
{
    if (exists(p_.params + "/bound"))
        return 0;
    int e = ops_.insmod(p_.module, "dev_addr=" + usb_mac(unit_id_, "dev_addr") + " host_addr=" +
                                       usb_mac(unit_id_, "host_addr"));
    if (e)
        fprintf(stderr, "funeos: usb net module not loaded: %s\n", strerror(e));
    else
        log_event("funeos: usb net module loaded\n");
    return e;
}

int Usb::write_set(UsbMode to, bool adb, bool cls)
{
    if (functions_wait())
        return EBUSY;
    role();
    if (to != UsbMode::Web)
        return write_functions(to, adb, cls);
    if (int r = web_refusal())
        return r;
    int e = write_functions(to, adb, true);
    if (!e && !web_bound()) {
        fprintf(stderr, "funeos: usb net not bound\n");
        e = EIO;
    }
    if (e)
        write_functions(UsbMode::Charge, adb, true);
    return e;
}

int Usb::write_functions(UsbMode to, bool adb, bool cls)
{
    const char* functions = functions_of(to, adb);
    bool audio = to == UsbMode::Audio, misc = audio || to == UsbMode::Web;
    names_ = true;
    switch_at_ = ops_.now_ms();
    if (kSonyUac && audio_end_ && current() == UsbMode::Audio)
        audio_end_();
    int e = ops_.put(p_.gadget + "/enable", "0");
    if (!e && audio) {
        uac_room();
        e = guard(true);
    }
    if (to == UsbMode::Web)
        e = e ? e : web_load();
    if (board::mtp()) {
        for (const char* k : {"idVendor", "idProduct"}) {
            const char* v = id_of(to, k);
            e = e ? e : ops_.put(p_.gadget + "/" + k, strncmp(v, "0x", 2) == 0 ? v + 2 : v);
        }
    }
    e = e ? e : ops_.put(p_.gadget + "/functions", functions);
    if (!e && !audio)
        guard(false);
    if (!e && cls) {
        e = ops_.put(p_.gadget + "/bDeviceClass", misc ? "239" : "0");
        e = e ? e : ops_.put(p_.gadget + "/bDeviceSubClass", misc ? "2" : "0");
        e = e ? e : ops_.put(p_.gadget + "/bDeviceProtocol", misc ? "1" : "0");
    }
    e = e ? e : ops_.put(p_.gadget + "/iManufacturer", board::kUsbMaker);
    e = e ? e : ops_.put(p_.gadget + "/iProduct", board::kDeviceName);
    if (!e)
        inquiry(p_.inquiry);
    int m = 0;
    const char* mw = audio ? "100" : "500";
    if (!e && board::kUsbMaxPowerByMode)
        e = m = ops_.put(p_.gadget + "/MaxPower", mw);
    int f = ops_.put(p_.gadget + "/enable", "1");
    enable_failed_ = f != 0;
    if (m && f)
        fprintf(stderr, "funeos: usb functions %s, max power %s and enable 1 not written\n", functions, mw);
    else if (m)
        fprintf(stderr, "funeos: usb functions %s, max power %s not written\n", functions, mw);
    else if (e || f)
        fprintf(stderr, "funeos: usb functions %s, write failed\n", functions);
    else
        log_event("funeos: usb functions %s\n", functions);
    if (kSonyUac && audio && !e && !f &&
        (trim(read_small(p_.guard_up + "/parameters/ready")) != "Y" || !exists(p_.uac_card))) {
        fprintf(stderr, "funeos: usb audio did not start\n");
        write_set(UsbMode::Charge, adb, true);
        return ENODEV;
    }
    return e ? e : f;
}

bool Usb::kick_now() const
{
    std::string s = read_state();
    return debug_ && !gone_ && bound() && exists(p_.gadget + "/configs/c.1/ffs.adb") && !adb_stash_ &&
           (s == "CONFIGURED" || (s == "suspended" && host_cfg_));
}

int Usb::put_ids(const std::vector<std::pair<const char*, const char*>>& ids)
{
    for (const auto& a : ids) {
        std::string p = p_.gadget + "/" + a.first;
        if (strncmp(a.first, "strings/", 8) == 0 && trim(read_small(p)) == a.second)
            continue;
        if (int e = ops_.put(p, a.second))
            return e;
    }
    return 0;
}

int Usb::unbind_first(bool& up)
{
    if (board::kGadgetLinkBound || !up)
        return 0;
    int e = ops_.put(p_.gadget + "/UDC", "\n");
    e = e == ENODEV ? 0 : e;
    up = e != 0;
    return e;
}

int Usb::link_set(UsbMode to, bool kick, int e)
{
    const char* fn = fn_of(to, debug_);
    std::string g = p_.gadget, c = g + "/configs/c.1/", udc = udc_name();
    bool up = bound();
    UsbMode was = current();
    e = e ? e : unbind_first(up);
    if (!e && fn && !exists(c + fn))
        e = ops_.symlink(g + "/functions/" + fn, c + fn);
    bool ids = !e;
    e = e ? e : put_ids(ids_of(to));
    if (!e && debug_ && !exists(c + "ffs.adb") && exists(g + "/functions/ffs.adb")) {
        e = ops_.symlink(g + "/functions/ffs.adb", c + "ffs.adb");
        adb_stash_ = adb_stash_ || (!e && up);
    }
    e = e ? e : cut(to, up);
    const char* by = nullptr;
    int b = e ? 0 : own_bind(udc, kick, by);
    if ((e || b) && !up && !board::kGadgetLinkBound)
        bind_old(was == UsbMode::Mtp && to != UsbMode::Mtp ? UsbMode::Charge : was, fn, udc);
    else if (e && ids && bound())
        put_ids(ids_of(was));
    return logged(to, e, b, by);
}

void Usb::bind_old(UsbMode was, const char* fn, const std::string& udc)
{
    std::string g = p_.gadget, c = g + "/configs/c.1/";
    const char *old = fn_of(was, debug_), *by = nullptr;
    int e = 0;
    for (const char* f : {fn, "ffs.mtp"})
        if (!e && f && (!old || strcmp(f, old) != 0) && exists(c + f))
            e = ops_.unlink(c + f);
    if (!e && old && !exists(c + old))
        e = ops_.symlink(g + "/functions/" + old, c + old);
    e = e ? e : put_ids(ids_of(was));
    int b = own_bind(udc, false, by);
    if (e || b)
        fprintf(stderr, "funeos: usb functions %s not put back whole: %s\n", functions_of(was, debug_),
                strerror(b ? b : e));
}

int Usb::cut(UsbMode to, bool up)
{
    std::string c = p_.gadget + "/configs/c.1/";
    const char* fn = fn_of(to, debug_);
    bool any = false;
    for (const char* f : {"mass_storage.0", uac_fn(), "ncm.usb0", "ffs.adb", "ffs.mtp"})
        if (f && (!fn || strcmp(f, fn) != 0) && (strcmp(f, "ffs.adb") != 0 || !debug_) && exists(c + f)) {
            any = true;
            if (int e = ops_.unlink(c + f))
                return e;
        }
    if (any || !up)
        return 0;
    int e = ops_.put(p_.gadget + "/UDC", "\n");
    return e == ENODEV ? 0 : e;
}

int Usb::own_bind(const std::string& udc, bool kick, const char*& by)
{
    std::string g = p_.gadget;
    by = "adbd binds";
    if ((board::kAdbdKick && kick) || (debug_ && exists(g + "/configs/c.1/ffs.adb") && !exists(p_.ffs + "/ep1")))
        return 0;
    by = nullptr;
    int b = udc.empty() ? ENODEV : ops_.put(g + "/UDC", udc);
    if (b == EBUSY && debug_ && bound()) {
        by = "bound by adbd";
        adb_stash_ = false;
        return 0;
    }
    if (!b)
        adb_stash_ = false;
    return b;
}

int Usb::logged(UsbMode to, int e, int b, const char* by)
{
    if (e || b)
        fprintf(stderr, "funeos: usb functions %s, write failed: %s\n", functions_of(to, debug_), strerror(e ? e : b));
    else if (by)
        log_event("funeos: usb functions %s, %s\n", functions_of(to, debug_), by);
    else
        log_event("funeos: usb functions %s\n", functions_of(to, debug_));
    return e ? e : b;
}

std::string Usb::id_note(UsbMode to) const
{
    return to == UsbMode::Web && !id_why_.empty() ? " id " + id_why_ : "";
}

int Usb::web_refusal() const { return !usb_web_listed() ? EOPNOTSUPP : unit_id_.empty() ? ENODATA : 0; }

int Usb::bind_set(UsbMode to, Owner own)
{
    if (board::kDacBridge && to == UsbMode::Audio)
        to = UsbMode::Charge;
    if (to == UsbMode::Mtp)
        return bind_mtp();
    if (board::kernel().gadget == board::Gadget::AndroidUsb)
        return write_set(to, !board::kAdbToggle || debug_, true);
    if (int r = to == UsbMode::Web ? web_refusal() : 0)
        return r;
    role();
    const char* fn = fn_of(to, debug_);
    std::string g = p_.gadget, c = g + "/configs/c.1/";
    bool audio = to == UsbMode::Audio, ncm = to == UsbMode::Web, store = fn && !audio && !ncm;
    bool kick = own != Owner::Writer && kick_now();
    int e = 0;
    fb_written_ = -1;
    fb_failed_ = false;
    if (fn && !exists(g + "/functions/" + fn))
        e = ops_.mkdir(g + "/functions/" + fn);
    if (fn && !exists(c + fn) && ncm) {
        for (const char* a : {"dev_addr", "host_addr"})
            e = e ? e : ops_.put(g + "/functions/" + fn + "/" + a, usb_mac(unit_id_, a));
    } else if (fn && !exists(c + fn)) {
        for (const auto& a : attrs_of(to))
            e = e ? e : ops_.put(g + "/functions/" + fn + "/" + a.first, a.second);
    }
    if (!e && store)
        inquiry(p_.inquiry);
    return link_set(to, kick, e);
}

void Usb::gadget(UsbMode to, bool cls)
{
    tried_mode_ = to;
    if (board::kernel().gadget != board::Gadget::Configfs) {
        const char* functions = functions_of(to, !board::kAdbToggle || debug_);
        if (int e = write_set(to, !board::kAdbToggle || debug_, cls)) {
            fprintf(stderr, "funeos: usb switch to %s failed\n", functions);
            switch_record("switch " + std::string(functions) + " " + std::to_string(e) + id_note(to));
            tries_ = 2;
            storage_failed_ = storage_failed_ || to == UsbMode::Storage;
            current_ = current();
            switch_state(to, "switch failed", false);
        } else if (to == UsbMode::Storage) {
            storage_failed_ = false;
        }
        return;
    }
    watch_ = 3;
    switch_recorded_ = false;
    int e = bind_set(to);
    if (!e) {
        if (to == UsbMode::Storage)
            storage_failed_ = false;
        return;
    }
    bool up = bound();
    std::string ls = links(), set = up ? ls + " kept" : "udc unbound, " + ls;
    fprintf(stderr, "funeos: usb switch to %s failed, %s\n", functions_of(to, debug_), set.c_str());
    switch_record("switch " + std::string(functions_of(to, debug_)) + " " + std::to_string(e) + " bound " +
                  (up ? "1 kept " + ls : "0 kept none down " + ls) + id_note(to));
    tries_ = 2;
    switch_recorded_ = true;
    storage_failed_ = storage_failed_ || to == UsbMode::Storage;
    current_ = current();
    switch_state(to, "switch failed, " + set, false);
}

void Usb::switch_record(const std::string& what)
{
    fail_record(p_.fail, "usb",
                what + " debug " + (debug_ ? "on" : "off") + " cfg " + (host_cfg_ ? "1" : "0") + " stash " +
                    (adb_stash_ ? "1" : "0"));
}

void Usb::switch_state(UsbMode to, const std::string& why, bool watched)
{
    switch_failed_ = true;
    bool away = board::kernel().gadget == board::Gadget::AndroidUsb && online_ == 0;
    bool store = to == UsbMode::Storage && !away && !(live() && current() == UsbMode::Storage) &&
                 (!watched || answer() == "storage");
    if (to == UsbMode::Audio) {
        failed_ = true;
    } else if (to == UsbMode::Mtp && watched) {
        if (!mtp_noted_)
            ev_.push_back({UsbEvent::Note, SdNote::MtpUnavailable});
        mtp_noted_ = true;
    } else if (to == UsbMode::Mtp) {
        mtp_failed(why);
    } else if (store && !switch_noted_) {
        switch_noted_ = true;
        ev_.push_back({UsbEvent::Note, SdNote::ExportFailed});
    }
}

void Usb::set_bridge(UsbBridge b)
{
    bridge_ = std::move(b);
    if (!board::kDacBridge || !bridge_reads(p_.bridge_mode, board::kBridgeOn))
        return;
    fprintf(stderr, "funeos: usb audio bridge found on at the start\n");
    fail_record(p_.fail, "usb", "bridge found on");
    bridge_at_ = BridgeAt::Leave;
    bridge_owed_ = true;
}

void Usb::bridge_up()
{
    if (bridge_owed_)
        bridge_leave();
}

void Usb::bridge_new()
{
    bridge_host_ = bridge_go_ = false;
    bridge_reads_ = 0;
    bridge_next_ = 0;
}

bool Usb::bridge_go()
{
    bridge_go_ = bridge_go_ || !bridge_.go || bridge_.go();
    return bridge_go_;
}

void Usb::bridge_failed(const char* why)
{
    fprintf(stderr, "funeos: usb audio bridge not on, %s\n", why);
    fail_record(p_.fail, "usb", std::string("bridge not on, ") + why);
    switch_state(UsbMode::Audio, why, false);
}

void Usb::bridge_leave()
{
    bridge_at_ = BridgeAt::Leave;
    bridge_ms_ = ops_.now_ms();
    bridge_stuck_ = bridge_owed_ = false;
    bridge_new();
    bridge_.dacs(false);
}

bool Usb::bridge_step(UsbMode want)
{
    if (!board::kDacBridge)
        return false;
    if (want != UsbMode::Audio) {
        if (bridge_at_ == BridgeAt::Charger) {
            bridge_.charger(false);
            bridge_at_ = BridgeAt::Rest;
        } else if (bridge_at_ == BridgeAt::Enter || bridge_at_ == BridgeAt::In) {
            bridge_leave();
        }
        return bridge_at_ != BridgeAt::Rest;
    }
    int64_t now = ops_.now_ms();
    if (online_ != 1) {
        bridge_new();
        if (bridge_at_ == BridgeAt::Rest)
            failed_ = switch_failed_ = false;
        else if (online_ == 0)
            bridge_step(UsbMode::Charge);
        return true;
    }
    if (bridge_at_ != BridgeAt::Rest || failed_ || !sd_.lun_empty() || (mtp_ && mtp_->running()) ||
        bridge_cable_ < 0 || now - bridge_cable_ < kBridgeCableMs || bridge_reads_ >= kBridgeReads ||
        now < bridge_next_ || (bridge_host_ && !bridge_go()))
        return true;
    tried_mode_ = UsbMode::Audio;
    bridge_ms_ = now;
    if (!bridge_.dacs)
        bridge_failed("no audio output");
    else if (!bridge_.charger(true))
        bridge_failed("the charger is not in reach");
    else
        bridge_at_ = BridgeAt::Charger;
    return true;
}

void Usb::bridge_poll()
{
    if (!bridge_waits() || bridge_owed_)
        return;
    bool late = ops_.now_ms() - bridge_ms_ >= kBridgeEnterMs;
    if (bridge_at_ == BridgeAt::Charger) {
        BridgeCharge c = bridge_.charger_state();
        if (!late && (c == BridgeCharge::Going || c == BridgeCharge::Off))
            return;
        bridge_host_ = c == BridgeCharge::Ready;
        if (bridge_host_ && bridge_go()) {
            bridge_at_ = BridgeAt::Enter;
            bridge_ms_ = ops_.now_ms();
            bridge_.dacs(true);
            return;
        }
        bridge_at_ = BridgeAt::Rest;
        bridge_.charger(false);
        if (bridge_host_)
            return;
        bridge_next_ = ops_.now_ms() + kBridgeReadMs;
        if (++bridge_reads_ >= kBridgeReads && c != BridgeCharge::NoHost)
            bridge_failed("the charger's state is not known");
        return;
    }
    board::BridgeState s = bridge_.state();
    if (s == board::BridgeState::Going && !(late && bridge_at_ == BridgeAt::Enter)) {
        if (late && !bridge_stuck_) {
            fprintf(stderr, "funeos: usb audio bridge off not answered after %lld ms\n", (long long)kBridgeEnterMs);
            fail_record(p_.fail, "usb", "bridge off not answered");
            bridge_stuck_ = true;
        }
        return;
    }
    if (bridge_at_ == BridgeAt::Enter) {
        if (s == board::BridgeState::On) {
            bridge_at_ = BridgeAt::In;
            current_ = current();
            log_event("funeos: usb audio bridge on\n");
            return;
        }
        bridge_failed("the codec did not take its usb mode");
        bridge_leave();
        return;
    }
    int64_t now = ops_.now_ms();
    bool off = s == board::BridgeState::Off;
    if ((!off || bridge_stuck_) && now - bridge_ms_ < kBridgeAgainMs)
        return;
    if (!off || !bridge_reads(p_.bridge_mode, board::kBridgeOff)) {
        if (!bridge_stuck_) {
            fprintf(stderr, "funeos: usb audio bridge still on, asked off again every second\n");
            fail_record(p_.fail, "usb", "bridge still on");
        }
        bridge_ms_ = now;
        bridge_stuck_ = true;
        if (off)
            bridge_.mode_off();
        else
            bridge_.dacs(false);
        return;
    }
    bridge_at_ = BridgeAt::Rest;
    current_ = current();
    log_event("funeos: usb audio bridge off\n");
    bridge_.charger(false);
    apply();
}

void Usb::apply()
{
    if (bridge_at_ != BridgeAt::Rest && target() != UsbMode::Audio && bridge_step(target()))
        return;
    if (!board::kUsbCleared || dac_in_ || host_ || adb_off_running() || script_holds() || !gadget_ready())
        return;
    if (off_owed_ && !debug_ && want_debug_ == debug_ && sd_.lun_empty()) {
        off_owed_ = false;
        log_event("funeos: usb export ended, adb off\n");
        off_pending_ = true;
        adb_spawn("off");
        return;
    }
    current_ = current();
    UsbMode want = target();
    if (want == UsbMode::Audio && current_ != UsbMode::Mtp && bridge_step(want))
        return;
    if (want == UsbMode::Mtp || current_ == UsbMode::Mtp) {
        switch_failed_ = switch_failed_ && !(want == current_ && live());
        return;
    }
    std::string c = trim(read_small(p_.gadget + "/bDeviceClass"));
    bool cls_ok = strtol(c.c_str(), nullptr, 0) == (want == UsbMode::Audio || want == UsbMode::Web ? 239 : 0);
    int mp = board::kUsbMaxPowerByMode ? atoi(trim(read_small(p_.gadget + "/MaxPower")).c_str()) : 0;
    bool power_ok = !board::kUsbMaxPowerByMode || mp == (want == UsbMode::Audio ? 100 : 500);
    bool held = board::kernel().gadget == board::Gadget::Configfs && !bound();
    bool waits = cable_waits();
    bool match = !debug_ && want == UsbMode::Charge ? current_ == UsbMode::Storage : current_ == want;
    bool same = match && !held && (!enable_failed_ || adb_pid_ > 0);
    if (match && held && !watch_ && tries_ == 0 && !waits) {
        fprintf(stderr, "funeos: usb udc found unbound, %s\n", functions_of(want, debug_));
        switch_record(std::string("udc found unbound ") + functions_of(want, debug_));
    }
    bool change = (!same || !cls_ok || !power_ok) && (current_ != UsbMode::Storage || sd_.lun_empty());
    bool whole = !debug_ || exists(p_.gadget + "/configs/c.1/ffs.adb") || !exists(p_.gadget + "/functions/ffs.adb");
    if (!change) {
        if (held) {
            tries_ = std::max(tries_, 1);
        } else if (whole && (!switch_failed_ || live())) {
            tries_ = 0;
            switch_failed_ = false;
        }
        failed_ = failed_ && (want != UsbMode::Audio || (switch_failed_ && !live()));
        names();
        return;
    }
    if (tried_mode_ != want)
        tries_ = 0;
    if (tries_ >= 2 || waits)
        return;
    tries_++;
    tried_mode_ = want;
    gadget(want, current_ == UsbMode::Audio || want == UsbMode::Audio || !cls_ok);
}

void Usb::names()
{
    if (names_done() || current_ == UsbMode::Audio || !sd_.lun_empty())
        return;
    log_event("funeos: usb names %s\n", board::kDeviceName);
    write_set(current_, board::kernel().gadget != board::Gadget::AndroidUsb || !board::kAdbToggle || debug_, false);
}

bool Usb::take(UsbEvent& e)
{
    if (ev_.empty())
        return false;
    e = ev_.front();
    ev_.pop_front();
    return true;
}

}
