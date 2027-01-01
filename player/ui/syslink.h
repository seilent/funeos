#pragma once
#include "../sys/sys.h"

namespace fd {

class SysLink {
public:
    virtual ~SysLink() = default;
    virtual bool exported() const = 0;
    virtual bool card_out() const = 0;
    virtual bool mounted() const = 0;
    virtual bool releasing() const = 0;
    virtual SdThen releasing_then() const = 0;
    virtual bool card_changing() const = 0;
    virtual bool card_run() const { return false; }
    virtual SdRun card_run_record() const { return SdRun{}; }
    virtual void set_card_step(uint32_t id, CardStep s)
    {
        (void)id;
        (void)s;
    }
    virtual void card_live(uint32_t id) { (void)id; }
    virtual uint32_t mounts() const { return 0; }
    virtual bool usb_offered() const = 0;
    virtual bool usb_listed() const { return false; }
    virtual bool usb_dialog() const { return false; }
    virtual bool usb_return(UsbMode m, UsbMode pick)
    {
        (void)pick;
        return set_usb_mode(m);
    }
    virtual bool usb_storage(bool from_dialog) = 0;
    virtual bool usb_mtp(bool from_dialog)
    {
        (void)from_dialog;
        return false;
    }
    virtual bool usb_web(bool from_dialog)
    {
        (void)from_dialog;
        return false;
    }
    virtual bool usb_mtp_up() const { return false; }
    virtual bool usb_web_up() const { return false; }
    virtual bool usb_web_failed() const { return false; }
    virtual bool usb_net_up() const { return false; }
    virtual bool usb_net_failed() const { return false; }
    virtual bool usb_net_off() const { return false; }
    virtual std::string usb_net_ip() const { return ""; }
    virtual std::string usb_net_host() const { return ""; }
    virtual std::string usb_net_dev() const { return ""; }
    virtual void usb_net_clear() {}
    virtual uint32_t usb_net_clears() const { return 0; }
    virtual bool usb_mtp_busy() const { return false; }
    virtual bool mtp_quiet() const { return true; }
    virtual uint32_t mtp_moving() const { return 0; }
    virtual uint32_t mtp_area_moving() const { return 0; }
    virtual void mtp_list_written(const std::string&) {}
    virtual bool usb_switch_failed() const { return false; }
    virtual UsbMode usb_failed_mode() const { return UsbMode::Prompt; }
    virtual void keep_playing() = 0;
    virtual void usb_audio_answer() {}
    virtual bool leave_storage(UsbLeave why) = 0;
    virtual UsbMode usb_row() const = 0;
    virtual bool charge_file() const = 0;
    virtual bool set_usb_mode(UsbMode m) = 0;
    virtual void set_usb_feedback(bool on) = 0;
    virtual void set_charge_limit(bool on) { (void)on; }
    virtual bool usb_debug_ok() const { return !exported(); }
    virtual void set_usb_debug(bool on) { (void)on; }
    virtual bool usb_debug_held() const { return false; }
    virtual bool usb_host() const { return false; }
    virtual bool set_usb_host(bool on) { return !on; }
    virtual bool usb_adb_down() const { return false; }
    virtual void set_charge_speed(int ma) { (void)ma; }
    virtual PowerOff power_off(bool confirmed) = 0;
    virtual void power_off_now() = 0;
    virtual bool power_pending() const { return false; }
    virtual bool poweroff_wanted() const { return false; }
    virtual bool recovery_wanted() const { return false; }
    virtual Heat heat() const { return Heat::None; }
    virtual bool warm() const { return false; }
    virtual void woke() {}
    virtual int battery() const = 0;
    virtual bool charging() const = 0;
    virtual bool charging_shown() const { return charging(); }
    virtual bool powered() const { return false; }
    virtual bool battery_ok() const = 0;
    virtual bool update_check(const std::string& path = "") = 0;
    virtual bool update_checking() const = 0;
    virtual bool update_busy() const { return update_checking(); }
    virtual bool upt_running() const { return false; }
    virtual bool update_run() = 0;
    virtual bool fw_list() { return false; }
    virtual bool fw_check(const FwImage& m)
    {
        (void)m;
        return false;
    }
    virtual bool fw_hand(const FwImage& m, bool keep, std::string& line, bool quiet = false)
    {
        (void)m;
        (void)keep;
        (void)line;
        (void)quiet;
        return false;
    }
    virtual bool pl_job(const PlJob& j)
    {
        (void)j;
        return false;
    }
    virtual bool pl_running() const { return false; }
    virtual uint32_t pl_min_seq(bool refused = true) const
    {
        (void)refused;
        return 0;
    }
    virtual bool pl_refuse(const std::string& line)
    {
        (void)line;
        return false;
    }
    virtual bool pl_refused(FwRefused& r) const
    {
        (void)r;
        return false;
    }
#ifdef FD_IMAGE_NOTICE
    virtual uint32_t notice_mark() const { return 0; }
    virtual uint32_t image_left_seq() const { return 0; }
    virtual void set_notice_mark(const std::string& version, uint32_t seq)
    {
        (void)version;
        (void)seq;
    }
#endif
    virtual bool tree_kept() const { return false; }
    virtual void tree_told() {}
    virtual bool set_pl_went(const std::string& line)
    {
        (void)line;
        return false;
    }
    virtual bool pl_went(sig::WentLine& w) const
    {
        (void)w;
        return false;
    }
    virtual bool pl_drop_marks(bool& any)
    {
        any = false;
        return false;
    }
    virtual bool pl_prev(sig::PrevLine& p) const
    {
        (void)p;
        return false;
    }
    virtual bool pl_left(sig::LeftLine& l) const
    {
        (void)l;
        return false;
    }
    virtual std::string pl_back_dir() const { return ""; }
    virtual bool pl_allow(const std::string& line)
    {
        (void)line;
        return false;
    }
    virtual bool pl_allow_drop(const std::string& line)
    {
        (void)line;
        return false;
    }
    virtual bool card_rw() const { return false; }
    virtual bool pl_locked() const { return false; }
    virtual bool pl_dev() const { return false; }
    virtual bool pl_go() const { return false; }
    virtual bool pl_mark(bool go, FwMark& k) const
    {
        (void)go;
        (void)k;
        return false;
    }
    virtual bool logs_copy() { return false; }
    virtual bool card_unchecked() const { return false; }
    virtual bool logs_copying() const { return false; }
    virtual bool logs_web() const { return false; }
    virtual bool logs_area() const { return false; }
    virtual std::string run_note(const std::string& name) const
    {
        (void)name;
        return "";
    }
    virtual bool set_run_note(const std::string& name, const std::string& text)
    {
        (void)name;
        (void)text;
        return false;
    }
    virtual std::string fw_build() const { return ""; }
    virtual std::string fw_version() const { return ""; }
    virtual bool formattable() const = 0;
    virtual bool format_too_large() const = 0;
    virtual bool format_too_small() const { return false; }
    virtual bool card_unfinished() const { return false; }
    virtual std::string card_foreign() const { return {}; }
    virtual bool card_exfat() const { return true; }
    virtual bool recovery_card() const { return true; }
    virtual bool format_whole() const { return false; }
    virtual std::string card_id() const = 0;
    virtual std::function<std::string()> card_cid() const { return {}; }
    virtual bool formatting() const = 0;
    virtual int format(FormatFs fs) = 0;
    virtual FormatFs card_fs() const { return FormatFs::Fat32; }
    virtual bool card_keeping() const { return false; }
    virtual bool card_checkable() const = 0;
    virtual bool card_checking() const = 0;
    virtual bool card_check_ends() const { return card_checking(); }
    virtual bool card_errors() const { return false; }
    virtual bool card_returning() const { return false; }
    virtual bool card_ro_check() const { return false; }
    virtual int check_card() = 0;
    virtual bool card_ejected() const { return false; }
    virtual bool card_left() const { return false; }
    virtual bool kernel_fix_left() const { return false; }
    virtual std::string card_named() const { return {}; }
    virtual bool eject_card() { return false; }
    virtual bool remount_card() { return false; }
};

class SysAdapter : public SysLink {
public:
    explicit SysAdapter(Sys& s) : s_(s) {}
    bool exported() const override { return s_.sd_state() == SdState::Exported; }
    bool card_out() const override { return s_.sd_state() == SdState::CardOut; }
    bool mounted() const override { return s_.sd_state() == SdState::Mounted; }
    bool releasing() const override { return s_.releasing(); }
    SdThen releasing_then() const override { return s_.releasing_then(); }
    bool card_changing() const override { return s_.card_changing(); }
    bool card_run() const override { return s_.card_run(); }
    SdRun card_run_record() const override { return s_.card_run_record(); }
    void set_card_step(uint32_t id, CardStep s) override { s_.set_card_step(id, s); }
    void card_live(uint32_t id) override { s_.card_live(id); }
    uint32_t mounts() const override { return s_.mounts(); }
    bool usb_offered() const override { return s_.usb_offered(); }
    bool usb_listed() const override { return s_.usb_listed(); }
    bool usb_dialog() const override { return s_.usb_dialog(); }
    bool usb_return(UsbMode m, UsbMode pick) override { return s_.usb_return(m, pick); }
    bool usb_storage(bool from_dialog) override { return s_.usb_storage(from_dialog); }
    bool usb_mtp(bool from_dialog) override { return s_.usb_mtp(from_dialog); }
    bool usb_web(bool from_dialog) override { return s_.usb_web(from_dialog); }
    bool usb_mtp_up() const override { return s_.usb_mtp_up(); }
    bool usb_web_up() const override { return s_.usb_web_up(); }
    bool usb_web_failed() const override { return s_.usb_web_failed(); }
    bool usb_net_up() const override { return s_.usb_net_up(); }
    bool usb_net_failed() const override { return s_.usb_net_failed(); }
    bool usb_net_off() const override { return s_.usb_net_off(); }
    std::string usb_net_ip() const override { return s_.usb_net_ip(); }
    std::string usb_net_host() const override { return s_.usb_net_host(); }
    std::string usb_net_dev() const override { return s_.usb_net_dev(); }
    void usb_net_clear() override { s_.usb_net_clear(); }
    uint32_t usb_net_clears() const override { return s_.usb_net_clears(); }
    bool usb_mtp_busy() const override { return s_.usb_mtp_busy(); }
    bool mtp_quiet() const override { return s_.mtp_quiet(); }
    uint32_t mtp_moving() const override { return s_.mtp_moving(); }
    uint32_t mtp_area_moving() const override { return s_.mtp_area_moving(); }
    void mtp_list_written(const std::string& path) override { s_.mtp_list_written(path); }
    bool usb_switch_failed() const override { return s_.usb_switch_failed(); }
    UsbMode usb_failed_mode() const override { return s_.usb_failed_mode(); }
    void keep_playing() override { s_.keep_playing(); }
    void usb_audio_answer() override { s_.usb_audio_answer(); }
    bool leave_storage(UsbLeave why) override { return s_.leave_storage(why); }
    UsbMode usb_row() const override { return s_.usb_row(); }
    bool charge_file() const override { return s_.usb_charge_file(); }
    bool set_usb_mode(UsbMode m) override { return s_.set_usb_mode(m); }
    void set_usb_feedback(bool on) override { s_.set_usb_feedback(on); }
    void set_charge_limit(bool on) override { s_.set_charge_limit(on); }
    bool usb_debug_ok() const override { return s_.usb_debug_ok(); }
    void set_usb_debug(bool on) override { s_.set_usb_debug(on); }
    bool usb_debug_held() const override { return s_.usb_debug_held(); }
    bool usb_host() const override { return s_.usb_host(); }
    bool set_usb_host(bool on) override { return s_.set_usb_host(on); }
    bool usb_adb_down() const override { return s_.usb_adb_down(); }
    void set_charge_speed(int ma) override { s_.set_charge_speed(ma); }
    PowerOff power_off(bool confirmed) override { return s_.power_off(confirmed); }
    void power_off_now() override { s_.power_off_now(false); }
    bool power_pending() const override { return s_.power_pending(); }
    bool poweroff_wanted() const override { return s_.poweroff_wanted(); }
    bool recovery_wanted() const override { return s_.recovery_wanted(); }
    Heat heat() const override { return s_.heat(); }
    bool warm() const override { return s_.warm(); }
    void woke() override { s_.woke(); }
    int battery() const override { return s_.battery_capacity(); }
    bool charging() const override { return s_.charging(); }
    bool charging_shown() const override { return s_.charging_shown(); }
    bool powered() const override { return s_.powered(); }
    bool battery_ok() const override { return s_.battery_ok(); }
    bool update_check(const std::string& path) override { return s_.update_check(path); }
    bool update_checking() const override { return s_.update_checking(); }
    bool update_busy() const override { return s_.update_busy(); }
    bool upt_running() const override { return s_.upt_running(); }
    bool update_run() override { return s_.update_run(); }
    bool fw_list() override { return s_.fw_list(); }
    bool fw_check(const FwImage& m) override { return s_.fw_check(m); }
    bool fw_hand(const FwImage& m, bool keep, std::string& line, bool quiet) override
    {
        return s_.fw_hand(m, keep, line, quiet);
    }
    bool pl_job(const PlJob& j) override { return s_.pl_job(j); }
    bool pl_running() const override { return s_.pl_running(); }
    uint32_t pl_min_seq(bool refused) const override { return s_.pl_min_seq(refused); }
    bool pl_refuse(const std::string& line) override { return s_.pl_refuse(line); }
    bool pl_refused(FwRefused& r) const override { return s_.pl_refused(r); }
#ifdef FD_IMAGE_NOTICE
    uint32_t notice_mark() const override { return s_.notice_mark(); }
    uint32_t image_left_seq() const override { return s_.image_left_seq(); }
    void set_notice_mark(const std::string& version, uint32_t seq) override { s_.set_notice_mark(version, seq); }
#endif
    bool tree_kept() const override { return s_.tree_kept(); }
    void tree_told() override { s_.tree_told(); }
    bool set_pl_went(const std::string& line) override { return s_.set_pl_went(line); }
    bool pl_went(sig::WentLine& w) const override { return s_.pl_went(w); }
    bool pl_drop_marks(bool& any) override { return s_.pl_drop_marks(any); }
    bool pl_prev(sig::PrevLine& p) const override { return s_.pl_prev(p); }
    bool pl_left(sig::LeftLine& l) const override { return s_.pl_left(l); }
    std::string pl_back_dir() const override { return s_.pl_back_dir(); }
    bool pl_allow(const std::string& line) override { return s_.pl_allow(line); }
    bool pl_allow_drop(const std::string& line) override { return s_.pl_allow_drop(line); }
    bool card_rw() const override { return s_.card_rw(); }
    bool card_unchecked() const override { return s_.card_unchecked(); }
    bool pl_locked() const override { return s_.pl_locked(); }
    bool pl_dev() const override { return s_.pl_dev(); }
    bool pl_go() const override { return s_.pl_go(); }
    bool pl_mark(bool go, FwMark& k) const override { return s_.pl_mark(go, k); }
    bool logs_copy() override { return s_.logs_copy(); }
    bool logs_copying() const override { return s_.logs_copying(); }
    bool logs_web() const override { return LogStream::offered(); }
    bool logs_area() const override { return fd::logs_area(); }
    std::string run_note(const std::string& name) const override { return s_.run_note(name); }
    bool set_run_note(const std::string& name, const std::string& text) override
    {
        return s_.set_run_note(name, text);
    }
    std::string fw_build() const override { return s_.fw_build(); }
    std::string fw_version() const override { return s_.fw_version(); }
    bool formattable() const override { return s_.formattable(); }
    bool format_too_large() const override { return s_.format_too_large(); }
    bool format_too_small() const override { return s_.format_too_small(); }
    bool card_unfinished() const override { return s_.card_unfinished(); }
    std::string card_foreign() const override { return s_.card_foreign(); }
    bool card_exfat() const override { return s_.card_exfat(); }
    bool recovery_card() const override { return s_.recovery_card(); }
    bool format_whole() const override { return s_.format_whole(); }
    std::string card_id() const override { return s_.card_id(); }
    std::function<std::string()> card_cid() const override { return s_.card_cid(); }
    bool formatting() const override { return s_.formatting(); }
    int format(FormatFs fs) override { return s_.format(fs); }
    FormatFs card_fs() const override { return s_.card_fs(); }
    bool card_keeping() const override { return s_.card_keeping(); }
    bool card_checkable() const override { return s_.checkable(); }
    bool card_checking() const override { return s_.checking(); }
    bool card_check_ends() const override { return s_.checking() || s_.sd().pending(); }
    bool card_errors() const override { return s_.card_errors(); }
    bool card_returning() const override { return s_.card_returning(); }
    bool card_ro_check() const override { return s_.card_ro_check(); }
    int check_card() override { return s_.check_card(); }
    bool card_ejected() const override { return s_.card_ejected(); }
    bool card_left() const override { return s_.card_left(); }
    bool kernel_fix_left() const override { return s_.kernel_fix_left(); }
    std::string card_named() const override { return s_.card_named(); }
    bool eject_card() override { return s_.eject_card(); }
    bool remount_card() override { return s_.remount_card(); }

private:
    Sys& s_;
};

}
