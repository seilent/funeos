#pragma once
#include <deque>
#include <string>

#include "sd.h"

namespace fd {

enum class UsbMode { Storage, Dock };
enum class UsbLeave { Manual, Dock, PowerOff, Other };

struct UsbPaths {
    std::string gadget, online, session, dock, start_ok;
    static UsbPaths at(const std::string& root, const std::string& run_dir, const std::string& dev_dir);
};

struct UsbEvent {
    enum Type { Dialog, DialogClose, ConfirmClose, Note } type;
    SdNote note = SdNote::CardError;
};

class Usb {
public:
    Usb(const UsbPaths& p, SdMachine& sd, SysOps& ops);
    void poll();
    bool configured() const { return state_ == "CONFIGURED"; }
    UsbMode mode() const { return dock_file_ ? UsbMode::Dock : row_; }
    UsbMode row() const { return row_; }
    bool dock_file() const { return dock_file_; }
    bool set_row(UsbMode m);
    bool offered() const;
    bool dialog() const { return dialog_; }
    std::string answer() const;
    void keep_playing();
    bool storage(bool from_dialog);
    bool leave(UsbLeave why);
    bool take(UsbEvent& e);

private:
    void apply();
    bool gadget_ready() const;
    void gadget(const char* functions);

    UsbPaths p_;
    SdMachine& sd_;
    SysOps& ops_;
    UsbMode row_ = UsbMode::Storage;
    std::string state_;
    int gone_ = 0;
    bool dialog_ = false, dock_file_ = false, unplug_error_ = false, tried_ = false;
    UsbMode tried_mode_ = UsbMode::Storage;
    std::deque<UsbEvent> ev_;
};

}
