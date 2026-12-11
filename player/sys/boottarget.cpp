#include "boottarget.h"

#include <cstdio>
#include <cstring>

#include "../lib/util.h"

namespace fd {

namespace {

SlotRole role_of(BootTarget t) { return t == BootTarget::Funeos ? SlotRole::Funeos : SlotRole::Stock; }

const char* role_name(SlotRole r) { return r == SlotRole::Funeos ? "funeos" : "android"; }

std::string failed(BootTarget t, const char* detail, const char* why)
{
    fprintf(stderr, "funeos: %s: %s\n", boot_target_name(t), detail);
    return why;
}

}

const char* boot_target_name(BootTarget t)
{
    switch (t) {
    case BootTarget::Funeos:
        return "boot funeos";
    case BootTarget::Android:
        return "boot android";
    case BootTarget::Fastboot:
        return "reboot to fastboot";
    case BootTarget::Recovery:
        return "reboot to recovery";
    case BootTarget::Reboot:
        return "reboot";
    }
    return "";
}

std::string boot_target_failed(BootTarget t)
{
    return std::string(t == BootTarget::Funeos ? "boot fune" : boot_target_name(t)) + " failed";
}

bool boot_switches(BootTarget t, const std::string& ab_conf, const std::string& cmdline)
{
    AbConfig cfg;
    bool slot = t == BootTarget::Funeos || t == BootTarget::Android;
    return slot && ab_config(ab_conf, cmdline, cfg) && cfg.self != role_of(t);
}

std::string boot_target(BootTarget t, const std::string& misc, const std::string& ab_conf, const std::string& cmdline,
                        const MiscIo& io)
{
    if (t == BootTarget::Reboot)
        return "";
    if (misc.empty())
        return failed(t, "no misc partition", "boot setting not saved");
    bool slot = t == BootTarget::Funeos || t == BootTarget::Android;
    AbConfig cfg;
    if (slot && !ab_config(ab_conf, cmdline, cfg))
        return slot_of(cmdline) < 0      ? failed(t, "no slot on the cmdline", "running system not known")
               : t == BootTarget::Funeos ? failed(t, "no slot roles in ab.conf", "fune not found")
                                         : failed(t, "no slot roles in ab.conf", "android not found");
    if (slot && cfg.self != role_of(t) && cfg.other != role_of(t))
        return t == BootTarget::Funeos ? failed(t, "no funeos slot", "fune not found")
                                       : failed(t, "no android slot", "android not found");
    BcbCommand c = t == BootTarget::Fastboot   ? BcbCommand::Bootloader
                   : t == BootTarget::Recovery ? BcbCommand::Recovery
                                               : BcbCommand::Clear;
    if (bcb_write(misc, c, io) != AbError::Ok)
        return failed(t, "misc not written", "boot setting not saved");
    if (!slot)
        return "";
    AbError e = AbError::Ok;
    if (cfg.self != role_of(t))
        e = ab_write(misc, 1 - cfg.own, AbEdit::Reset, io);
    else if (t == BootTarget::Funeos)
        e = ab_write(misc, cfg.own, AbEdit::Refill, io);
    if (t == BootTarget::Funeos && cfg.self == SlotRole::Funeos && cfg.own == 0 &&
        (e == AbError::Magic || e == AbError::Version || e == AbError::Crc))
        return kBootSlotReset;
    if (e != AbError::Ok)
        fprintf(stderr, "funeos: %s: %s\n", boot_target_name(t), ab_error_name(e));
    return e == AbError::Ok                                                    ? ""
           : e == AbError::Magic || e == AbError::Version || e == AbError::Crc ? "boot setting unreadable"
           : e == AbError::Unbootable                                          ? ab_error_name(e)
                                                                               : "boot setting not saved";
}

std::string boot_target(BootTarget t)
{
    return boot_target(t, misc_device(), read_text(kAbConfig), read_text("/proc/cmdline"));
}

bool boot_switches(BootTarget t) { return boot_switches(t, read_text(kAbConfig), read_text("/proc/cmdline")); }

std::string boot_slot_line(const std::string& ab_conf, const std::string& cmdline, const uint8_t* ab)
{
    int own = slot_of(cmdline);
    if (own < 0)
        return "running system not known";
    AbConfig cfg;
    std::string line = std::string("slot ") + (char)('a' + own);
    if (ab_config(ab_conf, cmdline, cfg))
        line += std::string(" ") + role_name(cfg.self);
    if (ab && ab_check(ab) == AbError::Ok && !ab_slot(ab, own).successful)
        line += ", " + std::to_string(ab_slot(ab, own).tries) + " boot tries left";
    return line;
}

std::string boot_slot_line()
{
    uint8_t raw[kAbSize];
    std::string misc = misc_device();
    bool have = !misc.empty() && ab_read(misc, raw) == AbError::Ok;
    return boot_slot_line(read_text(kAbConfig), read_text("/proc/cmdline"), have ? raw : nullptr);
}

std::string BootRequest::operator()(BootTarget t)
{
    std::string why = write_(t);
    printf("funeos: %s%s%s\n", boot_target_name(t), why.empty() ? "" : ", ", why.c_str());
    pending_ = why.empty();
    target_ = t;
    return why;
}

bool BootRequest::take(const std::string& run_dir)
{
    if (!pending_)
        return false;
    pending_ = false;
    const char* name = boot_target_name(target_);
    if (!write_atomic(run_dir + "/funeos.reboot", name, strlen(name)))
        fprintf(stderr, "funeos: %s/funeos.reboot not written\n", run_dir.c_str());
    return true;
}

}
