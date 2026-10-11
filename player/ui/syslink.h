#pragma once
#include "../sys/sys.h"

namespace fd {

class SysLink {
public:
    virtual ~SysLink() = default;
    virtual bool exported() const = 0;
    virtual bool card_out() const = 0;
    virtual bool usb_offered() const = 0;
    virtual bool usb_storage(bool from_dialog) = 0;
    virtual void keep_playing() = 0;
    virtual bool leave_storage(UsbLeave why) = 0;
    virtual UsbMode usb_row() const = 0;
    virtual bool dock_file() const = 0;
    virtual bool set_usb_mode(UsbMode m) = 0;
    virtual PowerOff power_off(bool confirmed) = 0;
    virtual int battery() const = 0;
};

class SysAdapter : public SysLink {
public:
    explicit SysAdapter(Sys& s) : s_(s) {}
    bool exported() const override { return s_.sd_state() == SdState::Exported; }
    bool card_out() const override { return s_.sd_state() == SdState::CardOut; }
    bool usb_offered() const override { return s_.usb_offered(); }
    bool usb_storage(bool from_dialog) override { return s_.usb_storage(from_dialog); }
    void keep_playing() override { s_.keep_playing(); }
    bool leave_storage(UsbLeave why) override { return s_.leave_storage(why); }
    UsbMode usb_row() const override { return s_.usb_row(); }
    bool dock_file() const override { return s_.usb_dock_file(); }
    bool set_usb_mode(UsbMode m) override { return s_.set_usb_mode(m); }
    PowerOff power_off(bool confirmed) override { return s_.power_off(confirmed); }
    int battery() const override { return s_.battery_capacity(); }

private:
    Sys& s_;
};

}
