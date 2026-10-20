#pragma once
#include <deque>
#include <string>

#include "sd.h"

namespace fd {

enum class UsbMode { Storage, Dock, Audio };
enum class UsbLeave { Manual, Dock, PowerOff, Other, Audio };

struct UsbPaths {
    std::string gadget, udc, online, session, dock, armed, start_ok, feedback;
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
    bool set_row(UsbMode m, bool user = true);
    bool armed() const { return armed_; }
    bool offered() const;
    bool dialog() const { return dialog_; }
    std::string answer() const;
    void keep_playing();
    bool storage(bool from_dialog);
    bool leave(UsbLeave why);
    bool take(UsbEvent& e);
    bool audio_up() const { return current_ == UsbMode::Audio; }
    bool failed() const { return failed_; }
    void set_feedback(bool on);
    bool unplugged() const { return read_state() == "DISCONNECTED"; }

private:
    void apply();
    bool gadget_ready() const;
    std::string read_state() const;
    std::string udc_name() const;
    UsbMode current() const;
    void gadget(UsbMode to, bool cls);
    int write_set(const char* functions, bool cls, bool audio);
    int bind_set(UsbMode to);
    bool bound() const;
    void watchdog();
    void feedback();

    UsbPaths p_;
    SdMachine& sd_;
    SysOps& ops_;
    bool armed_;
    UsbMode row_;
    std::string state_;
    int gone_ = 0;
    bool dialog_ = false, dock_file_ = false, unplug_error_ = false, failed_ = false, row_set_ = false;
    bool fb_want_ = true, fb_failed_ = false;
    int fb_written_ = -1;
    int tries_ = 0, watch_ = 0;
    pid_t guard_ = 0;
    UsbMode tried_mode_ = UsbMode::Storage, current_ = UsbMode::Storage;
    std::deque<UsbEvent> ev_;
};

}
