#pragma once
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "battery.h"
#include "sd.h"
#include "uevent.h"
#include "update.h"
#include "usb.h"

namespace fd {

class SysReaders {
public:
    virtual ~SysReaders() {}
    virtual void hold(HoldKind k) = 0;
    virtual bool held() = 0;
    virtual std::vector<SdTask> unheld() = 0;
    virtual void resume(bool left) = 0;
    virtual void poll() = 0;
    virtual void rescan() = 0;
    virtual void pause_at(SdStep s) = 0;
    virtual void card_dir(const std::string& name) = 0;
    virtual void append_ok(bool ok) = 0;
    virtual void card_ident(const FatVolume* v, const std::string& cid)
    {
        (void)v;
        (void)cid;
    }
    virtual void card_mounted(const std::string& names, bool canonical)
    {
        (void)names;
        (void)canonical;
    }
    virtual void card_formatted(const FatVolume& v, const std::string& cid)
    {
        (void)v;
        (void)cid;
    }
};

enum class UpdateNote { Missing, Bad, Battery };

struct SysEvent {
    enum Type { Toast, LowBattery, UsbDialog, UsbDialogClose, ConfirmClose, UpdateReady, UpdateFailed } type;
    SdNote note = SdNote::CardError;
    int capacity = 0;
    UpdateNote update = UpdateNote::Missing;
};

enum class PowerOff { Started, NeedConfirm, Refused };

class Sys : private SdHooks {
public:
    Sys(const std::string& root, const std::string& run_dir, const std::string& dev_dir, const std::string& data_dir,
        SysOps& ops, SysReaders& r);
    bool open();
    int fd() const { return sock_.fd(); }
    void start(int64_t now_ms);
    void on_uevent();
    void tick(int64_t now_ms);
    int64_t next_at() const { return next_; }
    bool take(SysEvent& e);

    SdState sd_state() const { return sd_.state(); }
    bool releasing() const { return sd_.releasing(); }
    SdThen releasing_then() const { return sd_.releasing_then(); }
    bool card_changing() const
    {
        return sd_.state() == SdState::Releasing || sd_.state() == SdState::Mounting;
    }
    SdMachine& sd() { return sd_; }
    uint32_t mounts() const { return sd_.mounts(); }
    bool usb_configured() const { return usb_.configured(); }
    bool usb_offered() const { return usb_.offered(); }
    bool usb_dialog() const { return usb_.dialog(); }
    UsbMode usb_mode() const { return usb_.mode(); }
    UsbMode usb_row() const { return usb_.row(); }
    bool usb_audio() const { return usb_.audio_up(); }
    bool usb_failed() const { return usb_.failed(); }
    void set_usb_feedback(bool on) { usb_.set_feedback(on); }
    bool usb_dock_file() const { return usb_.dock_file(); }
    void keep_playing() { usb_.keep_playing(); }
    bool usb_storage(bool from_dialog);
    bool set_usb_mode(UsbMode m, bool user = true);
    bool usb_armed() const { return usb_.armed(); }
    bool needs_confirm() const { return sd_.state() == SdState::Exported; }
    bool leave_storage(UsbLeave why);
    void retry()
    {
        sd_.retry();
        next_ = 0;
    }
    bool formattable() const { return sd_.formattable(); }
    std::string card_id() const { return sd_.card_id(); }
    bool formatting() const { return sd_.state() == SdState::Formatting; }
    int format()
    {
        next_ = 0;
        return sd_.format();
    }
    bool checkable() const { return sd_.checkable(); }
    bool checking() const { return sd_.checking() || sd_.card_repairing(); }
    int check_card()
    {
        next_ = 0;
        return sd_.check_card();
    }
    void on_child() { sd_.child(); }
    PowerOff power_off(bool confirmed);
    void power_off_now(bool battery);
    bool poweroff_wanted() const { return poweroff_; }
    bool update_check();
    bool update_checking() const { return upt_.running(); }
    bool update_run();
    bool recovery_wanted() const { return recovery_; }
    bool power_repair() const { return !battery_off_ && !recovery_ && battery_ok(); }
    int battery_capacity() const { return batt_.capacity(); }
    bool charging() const { return batt_.charging(); }
    bool charging_now() const { return batt_.charging_now(); }
    bool external_power() const { return batt_.external(); }
    bool cable() const { return batt_.cable() || !usb_.unplugged(); }
    bool battery_ok() const;

private:
    void hold(HoldKind k) override
    {
        upt_.cancel();
        upt_ok_ = false;
        r_.hold(k);
    }
    bool held() override { return !upt_.running() && r_.held(); }
    std::vector<SdTask> unheld() override;
    void resume(bool left) override { r_.resume(left); }
    void rescan() override { r_.rescan(); }
    void drain() override;
    void step(SdStep s) override { r_.pause_at(s); }
    void append_ok(bool ok) override { r_.append_ok(ok); }
    bool power_ok() override { return battery_ok(); }
    void note(SdNote n) override;
    void card_dir(const std::string& name) override { r_.card_dir(name); }
    void card_ident(const FatVolume* v, const std::string& cid) override { r_.card_ident(v, cid); }
    void card_mounted(const std::string& names, bool canonical) override { r_.card_mounted(names, canonical); }
    void card_formatted(const FatVolume& v, const std::string& cid) override { r_.card_formatted(v, cid); }
    void push(const SysEvent& e);
    void dispatch(const Uevent& e);
    void collect();
    void poll_update();
    void update_note(UpdateNote n, const char* why);
    void died(const std::string& then);

    SysReaders& r_;
    SdMachine sd_;
    Usb usb_;
    Battery batt_;
    UeventSocket sock_;
    std::deque<Uevent> pending_;
    std::deque<SysEvent> ev_;
    int64_t next_ = 0, check_at_ = 0;
    int polls_ = 0;
    bool poweroff_ = false, recovery_ = false, power_wait_ = false, battery_off_ = false;
    std::string upt_path_;
    UptChecker upt_;
    UptStamp upt_stamp_;
    bool upt_ok_ = false;
};

}
