#pragma once
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "../sig/sig.h"
#include "battery.h"
#include "charge.h"
#include "kseed.h"
#include "logstream.h"
#include "sd.h"
#include "uevent.h"
#include "update.h"
#include "usb.h"
#include "usbnet.h"
#ifdef FD_BOARD_A105
#include "a105upt.h"
#endif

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
    virtual void append(AppendKind a) = 0;
    virtual void card_writable(bool on) { (void)on; }
    virtual void raw_ok(bool ok) { (void)ok; }
    virtual void card_ident(const FatVolume* v, const std::string& cid)
    {
        (void)v;
        (void)cid;
    }
    virtual void card_mounted(const std::string& names) { (void)names; }
    virtual void card_masked(bool on) { (void)on; }
    virtual void card_formatted(const FatVolume& v, const std::string& cid)
    {
        (void)v;
        (void)cid;
    }
    virtual void card_out() {}
    virtual void card_formatting() {}
    virtual void card_error() {}
    virtual void mtp_paths(const std::vector<std::string>& paths, bool all)
    {
        (void)paths;
        (void)all;
    }
    virtual void mtp_end(const MtpEnd& e, bool mounted)
    {
        (void)e;
        (void)mounted;
    }
    virtual void mtp_art() {}
};

enum class UpdateNote { Missing, Bad, Battery, Other, Result };

struct SysEvent {
    enum Type { Toast, LowBattery, UsbDialog, UsbDialogClose, ConfirmClose, UpdateReady, UpdateFailed, FwReady,
                FwChecked, VendorFailed, PlFinished, PlEnded, UpdateCancelled, LogsCopied, UsbAudioIn,
                UsbAudioOut, UsbHostEnd, Heat } type;
    SdNote note = SdNote::CardError;
    int capacity = 0;
    UpdateNote update = UpdateNote::Missing;
    UptInfo upt;
    FwList fw;
    FwImage img;
    PlDone pl;
    LogsDone logs;
    FwQuiet quiet;
    std::string part;
    bool ok = false;
};

enum class PowerOff { Started, NeedConfirm, Refused };
enum class Heat : uint8_t { None, Cable, Off };

class Sys : private SdHooks {
public:
    ~Sys();
    Sys(const std::string& root, const std::string& run_dir, const std::string& dev_dir, const std::string& data_dir,
        SysOps& ops, SysReaders& r, ChargeOps* charge = nullptr, SpeedOps* speed = nullptr);
    bool open();
    int fd() const { return sock_.fd(); }
    void start(int64_t now_ms);
    void on_uevent();
    void tick(int64_t now_ms);
    int64_t next_at() const { return next_; }
    void set_screen(bool lit, bool moving)
    {
        lit_ = lit;
        moving_ = lit && moving;
    }
    bool take(SysEvent& e);

    SdState sd_state() const { return sd_.state(); }
    bool releasing() const { return sd_.releasing() || usb_.storage_waits(); }
    SdThen releasing_then() const
    {
        return usb_.storage_waits() && !sd_.releasing() ? SdThen::Export : sd_.releasing_then();
    }
    bool card_changing() const
    {
        return sd_.state() == SdState::Releasing || sd_.state() == SdState::Mounting;
    }
    SdMachine& sd() { return sd_; }
    bool card_run() const { return sd_.card_run(); }
    const SdRun& card_run_record() const { return sd_.run(); }
    void set_card_step(uint32_t id, CardStep s)
    {
        sd_.card_step(id, s);
        next_ = 0;
    }
    void card_live(uint32_t id) { sd_.card_live(id); }
    uint32_t mounts() const { return sd_.mounts(); }
    bool usb_configured() const { return usb_.configured(); }
    bool usb_offered() const { return usb_.offered(); }
    bool usb_listed() const { return usb_.listed(); }
    bool usb_dialog() const { return usb_.dialog(); }
    UsbMode usb_mode() const { return usb_.mode(); }
    UsbMode usb_row() const { return usb_.pick(); }
    bool usb_audio() const { return usb_.audio_up(); }
    bool usb_audio_due() const { return usb_.audio_due(); }
    bool usb_failed() const { return usb_.failed(); }
    bool usb_switch_failed() const
    {
        return usb_.switch_failed() || (usbnet_.failed() && usb_.effective() == UsbMode::Web);
    }
    UsbMode usb_failed_mode() const { return usb_.effective(); }
    void set_usb_feedback(bool on) { usb_.set_feedback(on); }
    void usb_resumed() { usb_.resumed(); }
    bool usb_host() const { return usb_.host(); }
    bool set_usb_host(bool on);
    bool usb_charge_file() const { return usb_.charge_file(); }
    bool usb_debug_ok() const { return sd_.state() != SdState::Exported; }
    void set_usb_debug(bool on, bool user = true)
    {
        next_ = 0;
        usb_.set_debug(on, user);
    }
    void hold_usb_debug() { usb_.hold_debug(); }
    bool usb_debug_held() const { return usb_.debug_held(); }
    bool usb_adb_down() const { return usb_.adb_down(); }
    void keep_playing() { usb_.keep_playing(); }
    void usb_audio_answer() { usb_.audio_answer(); }
    bool usb_storage(bool from_dialog);
    bool usb_mtp(bool from_dialog);
    bool usb_web(bool from_dialog);
    bool usb_mtp_up() const { return usb_.mtp_up(); }
    bool usb_web_up() const { return usb_.web_up(); }
    bool usb_web_failed() const { return usb_.web_failed(); }
    bool usb_mtp_busy() const { return usb_.mtp_busy(); }
    uint32_t mtp_seen() const { return mtp_seen_; }
    bool mtp_moves(std::vector<M3uMove>& moves) { return mtp_.take_moves(moves); }
    uint32_t mtp_moving() const { return mtp_.moving(); }
    bool mtp_area_moves(std::vector<M3uMove>& moves) { return mtp_.take_area(ops_.now_ms(), moves); }
    void mtp_followed() { mtp_.followed(); }
    void mtp_area_followed() { mtp_.area_followed(); }
    uint32_t mtp_area_moving() const { return mtp_.area_moving(); }
    bool user_area() const { return mtp_.area(); }
    bool area_bound() const { return mtp_.area_bound(); }
    bool mtp_quiet() const { return mtp_.quiet(ops_.now_ms()); }
    void mtp_list_written(const std::string& path) { mtp_.list_written(path); }
    void set_mtp_hook(std::function<bool()> f) { usb_.set_mtp_hook(std::move(f)); }
    void set_audio_end(std::function<void()> f) { usb_.set_audio_end(std::move(f)); }
    void set_bridge(std::function<void(bool)> dacs, std::function<board::BridgeState()> state,
                    std::function<bool()> go = {})
    {
        usb_.set_bridge({std::move(dacs), std::move(state), [this](bool on) { return regs_.bridge(on); },
                         [this] { return regs_.bridge_state(); }, std::move(go), [this] { regs_.bridge_off(); }});
    }
    void bridge_up() { usb_.bridge_up(); }
    CardGate& mtp_gate() { return mtp_.gate(); }
    void mtp_off(int64_t bound_ms) { mtp_.off(bound_ms); }
    void mtp_quit(int64_t bound_ms) { usb_.mtp_quit(bound_ms); }
    void web_quit()
    {
        usbnet_.stop();
        usb_.web_quit();
    }
    void set_netoff(bool on) { netoff_ = on; }
    bool usb_net_off() const { return netoff_; }
    bool usb_net_up() const { return usbnet_.up(); }
    bool usb_net_failed() const { return usbnet_.failed(); }
    const std::string& usb_net_ip() const { return usbnet_.ip(); }
    const std::string& usb_net_host() const { return usbnet_.host(); }
    const std::string& usb_net_dev() const { return usbnet_.dev(); }
    void usb_net_clear() { usbnet_.clear(); }
    uint32_t usb_net_clears() const { return usbnet_.clears(); }
    bool set_usb_mode(UsbMode m, bool user = true);
    bool usb_return(UsbMode m, UsbMode pick);
    void set_usb_start(UsbMode m)
    {
        usb_start_ = m;
        usb_start_set_ = true;
    }
    bool needs_confirm() const { return sd_.state() == SdState::Exported; }
    bool leave_storage(UsbLeave why);
    void retry()
    {
        sd_.retry();
        next_ = 0;
    }
    bool formattable() const { return sd_.formattable(); }
    bool format_too_large() const { return sd_.format_too_large(); }
    bool format_too_small() const { return sd_.format_too_small(); }
    bool card_unfinished() const { return sd_.card_unfinished(); }
    const std::string& card_foreign() const { return sd_.foreign(); }
    bool card_exfat() const { return sd_.reads_exfat(); }
    bool card_errors() const { return sd_.errors_held(); }
    bool card_returning() const { return sd_.returning(); }
    bool card_ro_check() const { return sd_.card_ro_check(); }
    bool recovery_card() const { return sd_.recovery_card(); }
    bool format_whole() const { return sd_.format_whole(); }
    std::string card_id() const { return sd_.card_id(); }
    std::function<std::string()> card_cid() const { return sd_.card_cid(); }
    bool formatting() const { return sd_.state() == SdState::Formatting || kscreen_; }
    int format(FormatFs fs);
    FormatFs card_fs() const { return sd_.card_fs(); }
    bool card_keeping() const { return kphase_ != KPhase::None; }
    void set_keep_gate(bool safe, std::function<bool()> healthy)
    {
        ksafe_ = safe;
        khealthy_ = std::move(healthy);
    }
    bool checkable() const { return sd_.checkable(); }
    bool checking() const { return sd_.checking() || sd_.card_repairing(); }
    int check_card()
    {
        next_ = 0;
        return sd_.check_card();
    }
    bool eject_card()
    {
        next_ = 0;
        return sd_.eject_card();
    }
    bool remount_card()
    {
        next_ = 0;
        return sd_.remount_card();
    }
    bool card_ejected() const { return sd_.held_out(); }
    bool card_left() const { return card_left_; }
    bool kernel_fix_left() const { return kfix_left_; }
    const std::string& card_named() const { return sd_.check_named(); }
    void on_child()
    {
        sd_.child();
        next_ = 0;
    }
    PowerOff power_off(bool confirmed);
    void power_off_now(bool battery);
    bool poweroff_wanted() const { return poweroff_; }
    bool power_pending() const { return power_wait_ || (board::card_image(board::kUpdateKind) && arm_.arming()); }
    bool update_check(const std::string& path = "");
    bool update_checking() const { return upt_.running() || fw_.running() || pl_.running(); }
    bool upt_running() const { return upt_.running(); }
    bool update_busy() const { return upt_.busy() || fw_.busy(); }
    bool fw_list();
    bool fw_check(const FwImage& m);
    bool fw_hand(const FwImage& m, bool keep, std::string& line, bool quiet = false);
    bool pl_job(PlJob j);
    bool pl_running() const { return pl_.running(); }
    uint32_t pl_min_seq(bool refused = true) const;
    uint32_t link_floor() const;
    uint32_t image_left_seq() const;
    bool image_left();
    bool pl_refuse(const std::string& line);
    bool pl_refused(FwRefused& r) const;
#ifdef FD_IMAGE_NOTICE
    uint32_t notice_mark() const { return notice_mark_; }
    void set_notice_mark(const std::string& version, uint32_t seq);
#endif
    bool tree_kept() const { return tree_kept_; }
    void tree_told();
    bool set_pl_went(const std::string& line);
    bool pl_went(sig::WentLine& w) const;
    bool pl_drop_marks(bool& any);
    bool pl_prev(sig::PrevLine& p) const;
    bool pl_allow(const std::string& line);
    bool pl_allow_drop(const std::string& line) const { return fd::pl_allow_drop(data_, line); }
    bool card_rw() const { return kwritable_; }
    bool card_unchecked() const { return sd_.state() == SdState::Mounted && sd_.loose(); }
    bool pl_left(sig::LeftLine& l) const;
    std::string pl_back_dir() const;
    bool pl_locked() const { return exists(run_ + "/plslot.lock"); }
    bool pl_dev() const { return exists(data_ + "/dev/funeos"); }
    bool pl_go() const { return exists(data_ + "/player.go"); }
    bool pl_mark(bool go, FwMark& k) const;
    bool pl_dark() const;
    bool logs_copy();
    bool logs_copying() const { return logs_.running(); }
    LogStream& log_stream() { return stream_; }
    void logs_stop()
    {
        logs_.stop();
        stream_.stop();
    }
    std::string run_note(const std::string& name) const;
    bool set_run_note(const std::string& name, const std::string& text);
    const std::string& fw_build() const { return fw_build_; }
    const std::string& fw_version() const { return fw_version_; }
    std::string card_writer();
    std::string update_blocked() const;
    bool image_arm(const std::string& file, std::function<std::string()> copy = {});
    bool image_arm_take(std::string& why) { return arm_.take(why); }
    void set_update_floor(uint32_t seq) { upt_floor_ = seq; }
#ifdef FD_BOARD_A105
    void set_upd_env(const UpdEnv* env) { upd_env_ = env; }
#endif
    bool update_run();
    bool recovery_wanted() const { return recovery_ || (board::card_image(board::kUpdateKind) && arm_.arming()); }
    bool power_repair() const { return !battery_off_ && !recovery_ && battery_ok(); }
    int battery_capacity() const { return batt_.capacity(); }
    int battery_level() const { return batt_.level(); }
    bool charging() const { return !drained() && (batt_.charging() || charge_full()); }
    bool charging_shown() const { return !drained() && (batt_.charging_shown() || charge_full()); }
    bool charging_now() const { return !drained() && batt_.charging_now() && !charge_full(); }
    bool external_power() const { return batt_.external(); }
    bool powered() const { return batt_.powered(); }
    bool on_cable() const { return batt_.on_cable(); }
    bool held_on() const { return board::kExtNeedsCharging && !drained() && batt_.on_cable() && !batt_.onbatt(); }
    bool cable() const { return batt_.cable() || !usb_.unplugged(); }
    bool cable_now() const { return batt_.cable_now() || !usb_.unplugged(); }
    int64_t charge_look_ms();
    bool battery_ok() const;
    Heat heat() const { return heat_; }
    bool warm() const { return batt_.warm(); }
    void woke()
    {
        if (batt_.woke())
            next_ = 0;
    }
    void dispatch(const Uevent& e);
    void lost();
    bool charge_available() const
    {
        return *board::kChargeCare   ? care_.available()
               : *board::kChargeStop ? stop_.available()
               : *board::kChargeRegs ? regs_.available()
                                     : charge_.available();
    }
    bool hold() const { return hold_; }
    void set_charge_limit(bool on)
    {
        if (*board::kChargeCare) {
            care_.set(on);
            return;
        }
        if (*board::kChargeStop) {
            stop_.set(on, cable(), batt_.cell_mv());
            return;
        }
        if (*board::kChargeRegs) {
            regs_.limit(on);
            return;
        }
        cable_ = cable();
        charge_.set(on, cable_);
    }
    void leave();
    bool speed_ok() const { return *board::kChargeRegs ? regs_.available() : speed_.available(); }
    void set_charge_speed(int ma)
    {
        if (*board::kChargeRegs)
            regs_.speed(ma);
        else
            speed_.set(ma);
    }

private:
    enum class KPhase : uint8_t { None, Prep, Format, Start, Run };

    bool charge_full() const
    {
        return ((charge_.done() && cable_) || care_.full() || stop_.held() || regs_.full()) && cable();
    }
    void power_go()
    {
        if constexpr (board::card_image(board::kUpdateKind)) {
            if (arm_.arming()) {
                copy_cancel_ = true;
                power_wait_ = true;
                next_ = 0;
                return;
            }
        }
        poweroff_ = true;
    }
    void image_end();
    bool image_kept();
    void copy_cancelled();
    bool armed_poll();
    static bool exists(const std::string& p);
    bool drained() const { return usb_.bridged() || regs_.back_due(); }
    uint32_t left_seq() const;
    uint32_t image_floor() const { return std::max(upt_floor_, fw_seq_); }
    void charge_begin();
    bool charge_cable();
    void hold(HoldKind k) override
    {
        upt_.cancel();
        copy_cancel_ = true;
        if (!fw_.off_card())
            fw_.cancel();
        if (!pl_.off_card())
            pl_.cancel();
        logs_.cancel();
        upt_ok_ = false;
        mtp_.hold(k, ops_.now_ms());
        r_.hold(k);
    }
    bool held() override
    {
        return !upt_.running() && !arm_.copying() && (!fw_.running() || fw_.off_card()) &&
               (!pl_.running() || pl_.off_card()) && !logs_.running() && mtp_.held() && r_.held();
    }
    std::vector<SdTask> unheld() override;
    void resume(bool left) override;
    void rescan() override { r_.rescan(); }
    void drain() override;
    void step(SdStep s) override { r_.pause_at(s); }
    void append(AppendKind a) override { r_.append(a); }
    void card_writable(bool on) override
    {
        kwritable_ = on;
        r_.card_writable(on);
    }
    void raw_ok(bool ok) override { r_.raw_ok(ok); }
    bool power_ok() override { return battery_ok(); }
    void note(SdNote n) override;
    void card_ident(const FatVolume* v, const std::string& cid) override
    {
        kid_on_ = v != nullptr;
        if (v)
            kid_ = *v;
        kid_cid_ = cid;
        r_.card_ident(v, cid);
    }
    void card_mounted(const std::string& names) override { r_.card_mounted(names); }
    void card_masked(bool on) override { r_.card_masked(on); }
    void card_formatted(const FatVolume& v, const std::string& cid) override { r_.card_formatted(v, cid); }
    void format_end(bool spawned, bool ok) override;
    void card_made(const FatVolume& v, const std::string& cid) override;
    void card_out() override
    {
        mtp_.card_out();
        r_.card_out();
    }
    void card_formatting() override { r_.card_formatting(); }
    void card_error() override { r_.card_error(); }
    void keep_tick();
    void prepped(const KDone& d);
    void kept(const KDone& d);
    void keep_start(bool screen);
    void keep_resume();
    void keep_quit();
    void keep_reset();
    void push(const SysEvent& e);
    void collect();
    void usb_id();
    void poll_update();
    void update_note(UpdateNote n, const char* why, const UptInfo& info = UptInfo());
    void update_note(UpdateNote n, const UptInfo& info);
    void died(const std::string& then);
    void mtp_card();
    void mtp_events(int64_t now);
    void read_hold();
    void heat_start(int64_t now);
    void heat_tick(int64_t now);
    void heat_off(int64_t now);
    bool heat_clear();
    bool heat_mark(int c, int early);
#ifdef FD_IMAGE_NOTICE
    void read_notice_mark();
#endif
    void usb_dac_scan(bool late = false);

    SysReaders& r_;
    SysOps& ops_;
    SdMachine sd_;
    Mtp mtp_;
    Usb usb_;
    UsbNet usbnet_;
    Battery batt_;
    AxpOps axp_;
    Charge charge_;
    BoardSpeedOps speed_ops_;
    ChargeSpeed speed_;
    ChargeCare care_;
    ChargeStop stop_;
    ChargeRegs regs_;
    UsbHold usb_hold_;
    UeventSocket sock_;
    std::deque<Uevent> pending_;
    std::deque<SysEvent> ev_;
    static constexpr int64_t kCheckMs = 1000, kCheckDarkMs = 2000, kCheckWaitMs = 3000, kStirMs = 5000,
                             kHostEndMs = 3000, kUsbNodeMs = 2000, kChargeWaitMs = 30000, kHeatOutMs = 5000,
                             kHeatOffMs = 10000, kHeatFormatMs = 60000, kHeatEarlyMs = 300000, kChargeLookMs = 3600000;
    int64_t dark_check(int64_t now) const;
    bool at_rest() const;
    int64_t next_ = 0, check_at_ = 0, usb_at_ = 0;
    int64_t stirred_ = 0;
    bool lit_ = true, moving_ = false;
    int polls_ = 0;
    uint32_t mtp_seen_ = 0;
    bool poweroff_ = false, recovery_ = false, power_wait_ = false, battery_off_ = false, cable_ = false;
    bool netoff_ = board::kHasWifi;
    UsbMode usb_start_ = UsbMode::Storage;
    bool usb_start_set_ = false;
    std::string upt_root_, upt_path_, upt_want_, hold_path_;
    bool hold_ = false;
    int usb_card_ = -1;
    int64_t charge_at_ = 0;
    int64_t host_end_at_ = 0, usb_node_at_ = 0;
    int64_t heat_out_at_ = -1, heat_off_at_ = 0, heat_began_ = 0;
    static constexpr int kHeatEarly = 2;
    int heat_early_ = 0;
    bool heat_held_ = false, heat_tell_ = false;
    Heat heat_ = Heat::None;
    UptChecker upt_;
    FwLister fw_;
    PlWorker pl_;
    std::atomic<bool> copy_cancel_{false};
    ImageArmer arm_;
    LogStream stream_;
    LogCopier logs_;
    bool want_read_ = false, want_ = false, want_run_ = false;
    std::string fw_build_, fw_version_, data_, run_;
    bool card_left_ = false, kfix_left_ = false, tree_kept_ = false;
    uint32_t fw_seq_ = 0;
#ifdef FD_IMAGE_NOTICE
    uint32_t notice_mark_ = 0;
#endif
    WriterCheck writer_;
    KKeeper keep_;
    KPhase kphase_ = KPhase::None;
    FormatFs kfs_ = FormatFs::Fat32;
    std::string root_, kdir_, kcid_, kid_cid_;
    FatVolume kid_;
    bool kid_on_ = false, kwritable_ = false, kheld_ = false, kfresh_ = false, kbound_ = false, khold_ = false;
    bool kscreen_ = false, ksafe_ = false;
    uint32_t ktried_ = 0xffffffffu;
    std::function<bool()> khealthy_;
    mutable std::string refused_bad_, went_bad_;
    UptStamp upt_stamp_;
    UptInfo upt_info_;
    uint32_t upt_floor_ = sig::running_seq();
    bool upt_ok_ = false, upt_data_ = false;
    const UpdEnv* upd_env_ = nullptr;
};

}
