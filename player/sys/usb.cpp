#include "usb.h"

#include <cstdio>
#include <unistd.h>

#include "../lib/util.h"

namespace fd {

namespace {

bool exists(const std::string& p) { return access(p.c_str(), F_OK) == 0; }

}

UsbPaths UsbPaths::at(const std::string& root, const std::string& run_dir, const std::string& dev_dir)
{
    UsbPaths p;
    p.gadget = root + "/sys/class/android_usb/android0";
    p.online = root + "/sys/class/power_supply/usb/online";
    p.session = run_dir + "/funeos.usb";
    p.dock = dev_dir + "/dock";
    p.start_ok = root + "/tmp/start.ok";
    return p;
}

Usb::Usb(const UsbPaths& p, SdMachine& sd, SysOps& ops) : p_(p), sd_(sd), ops_(ops) {}

std::string Usb::answer() const { return trim(read_small(p_.session)); }

bool Usb::gadget_ready() const { return exists(p_.start_ok); }

void Usb::poll()
{
    state_ = trim(read_small(p_.gadget + "/state"));
    dock_file_ = exists(p_.dock);
    bool gone = state_ == "DISCONNECTED" || trim(read_small(p_.online)) == "0";
    gone_ = gone ? gone_ + 1 : 0;
    if (!gone_)
        unplug_error_ = false;
    if (gone_ && dialog_) {
        dialog_ = false;
        ev_.push_back({UsbEvent::DialogClose});
    }
    if (gone_ == 3) {
        unlink(p_.session.c_str());
        fprintf(stderr, "funeos: usb disconnected, plug session ends\n");
        if (sd_.state() == SdState::Exported)
            ev_.push_back({UsbEvent::ConfirmClose});
    }
    if (gone_ >= 3 && sd_.state() == SdState::Exported) {
        if (sd_.unexport(true, true)) {
            unplug_error_ = false;
        } else if (!unplug_error_) {
            unplug_error_ = true;
            ev_.push_back({UsbEvent::Note, SdNote::CardError});
        }
    }
    if (offered() && !dialog_ && answer().empty()) {
        dialog_ = true;
        ev_.push_back({UsbEvent::Dialog});
    }
    apply();
}

bool Usb::offered() const
{
    return configured() && mode() == UsbMode::Storage && sd_.state() != SdState::Exported && gadget_ready();
}

void Usb::keep_playing()
{
    dialog_ = false;
    write_atomic(p_.session, "keep\n", 5);
}

bool Usb::storage(bool from_dialog)
{
    state_ = trim(read_small(p_.gadget + "/state"));
    if ((from_dialog || dialog_ || answer().empty()) && configured()) {
        dialog_ = false;
        write_atomic(p_.session, "storage\n", 8);
    }
    if (!configured() || mode() != UsbMode::Storage || !gadget_ready())
        return false;
    if (sd_.state() == SdState::Exported)
        return true;
    return sd_.export_card();
}

bool Usb::set_row(UsbMode m)
{
    if (m == UsbMode::Dock && sd_.state() == SdState::Exported)
        return false;
    row_ = m;
    apply();
    return true;
}

bool Usb::leave(UsbLeave why)
{
    if (sd_.state() == SdState::Exported && !sd_.unexport(why != UsbLeave::PowerOff, false))
        return false;
    if (why == UsbLeave::Dock) {
        row_ = UsbMode::Dock;
        apply();
    }
    return true;
}

void Usb::gadget(const char* functions)
{
    int e = ops_.put(p_.gadget + "/enable", "0");
    e = e ? e : ops_.put(p_.gadget + "/functions", functions);
    int f = ops_.put(p_.gadget + "/enable", "1");
    fprintf(stderr, "funeos: usb functions %s%s\n", functions, e || f ? ", write failed" : "");
}

void Usb::apply()
{
    if (!gadget_ready())
        return;
    bool storage = trim(read_small(p_.gadget + "/functions")).find("mass_storage") != std::string::npos;
    bool change = mode() == UsbMode::Dock ? storage && sd_.lun_empty() : !storage;
    if (!change) {
        tried_ = false;
        return;
    }
    if (tried_ && tried_mode_ == mode())
        return;
    tried_ = true;
    tried_mode_ = mode();
    gadget(mode() == UsbMode::Dock ? "adb" : "mass_storage,adb");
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
