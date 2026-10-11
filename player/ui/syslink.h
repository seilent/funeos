#pragma once
#include "../sys/sys.h"

namespace fd {

class SysLink {
public:
    virtual ~SysLink() = default;
    virtual bool exported() const = 0;
    virtual bool usb_offered() const = 0;
    virtual bool usb_storage(bool from_dialog) = 0;
    virtual void keep_playing() = 0;
    virtual bool leave_storage() = 0;
    virtual PowerOff power_off(bool confirmed) = 0;
    virtual int battery() const = 0;
};

class SysAdapter : public SysLink {
public:
    explicit SysAdapter(Sys& s) : s_(s) {}
    bool exported() const override { return s_.sd_state() == SdState::Exported; }
    bool usb_offered() const override { return s_.usb_offered(); }
    bool usb_storage(bool from_dialog) override { return s_.usb_storage(from_dialog); }
    void keep_playing() override { s_.keep_playing(); }
    bool leave_storage() override { return s_.leave_storage(UsbLeave::Manual); }
    PowerOff power_off(bool confirmed) override { return s_.power_off(confirmed); }
    int battery() const override { return s_.battery_capacity(); }

private:
    Sys& s_;
};

}
