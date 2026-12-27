#pragma once
#include <deque>
#include <functional>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "../board/board.h"
#include "charge.h"
#include "mtp.h"
#include "sd.h"

namespace fd {

enum class UsbMode { Storage, Charge, Audio, Mtp, Prompt, Web };
constexpr int64_t kMtpHookMs = 300;
constexpr int64_t kUsbHostMs = 5000;
constexpr int64_t kUsbStuckMs = 10000;
constexpr int64_t kAdbScriptMs = 10000;

static_assert(!board::kUsbWeb ||
                  (board::kUsbCleared && FD_WEB && board::kWebPeers > 0 && board::kDhcpId > 0 &&
                   (board::kKernels[std::size(board::kKernels) - 1].gadget == board::Gadget::Configfs) ==
                       !*board::kUsbWebModule),
              "kUsbWeb needs a cleared gadget, configfs or android_usb with a module, the web helper and a DHCP account");
constexpr bool kUsbWebKept = !*board::kUsbWebModule;
constexpr const char* kUsbWebParams = "/sys/module/funeos_ncm/parameters";

bool usb_web_listed();
#ifndef FD_ALSA
void usb_web_shot();
#endif
std::string usb_mac(const std::string& id, const char* attr);

inline std::vector<UsbMode> usb_picks()
{
    std::vector<UsbMode> v = {UsbMode::Prompt, UsbMode::Storage, UsbMode::Charge};
    if (board::kUsbDac)
        v.push_back(UsbMode::Audio);
    if (board::mtp())
        v.push_back(UsbMode::Mtp);
    if (usb_web_listed())
        v.push_back(UsbMode::Web);
    return v;
}
enum class UsbLeave { Manual, Charge, PowerOff, Other, Audio, Mtp, Web };

struct UsbBridge {
    std::function<void(bool)> dacs;
    std::function<board::BridgeState()> state;
    std::function<bool(bool)> charger;
    std::function<BridgeCharge()> charger_state;
    std::function<bool()> go;
    std::function<void()> mode_off;
};

struct UsbPaths {
    std::string gadget, udc, session, charge, start_ok, start_ok_old, feedback, inquiry, ffs, proc, script,
        fail, role, role_set, composite, ntb, guard, guard_up, uac_card, vm, buddyinfo, module, params, bridge_mode;
    static UsbPaths at(const std::string& root, const std::string& run_dir, const std::string& dev_dir);
};

struct UsbEvent {
    enum Type { Dialog, DialogClose, ConfirmClose, Note } type;
    SdNote note = SdNote::CardError;
};

class Usb {
public:
    Usb(const UsbPaths& p, SdMachine& sd, SysOps& ops, Mtp* mtp = nullptr);
    void set_online(int v)
    {
        if (enable_failed_ && online_ == 0 && v == 1)
            tries_ = 0;
        if (!board::kGadgetLinkBound && v >= 0 && v != online_) {
            tries_ = 0;
            mtp_blocked_ = false;
        }
        online_ = v;
    }
    bool at_rest(int online) const;
    void set_dac_in(bool in) { dac_in_ = in; }
    bool set_host(bool on);
    bool host() const { return host_; }
    void poll();
    void mtp_poll();
    void mtp_quit(int64_t bound_ms);
    UsbMode effective() const;
    bool mtp(bool from_dialog);
    bool mtp_up() const { return current_ == UsbMode::Mtp && !mtp_over_; }
    bool mtp_waiting() const { return mtp_wait_; }
    bool mtp_busy() const { return mtp_wait_ || (mtp_ && mtp_->running()) || mtp_up(); }
    void set_mtp_hook(std::function<bool()> f) { mtp_hook_ = std::move(f); }
    void set_audio_end(std::function<void()> f) { audio_end_ = std::move(f); }
    void set_bridge(UsbBridge b);
    void bridge_up();
    void bridge_poll();
    bool bridged() const { return board::kDacBridge && bridge_at_ >= BridgeAt::Enter; }
    bool bridge_waits() const
    {
        return board::kDacBridge && bridge_at_ != BridgeAt::Rest && bridge_at_ != BridgeAt::In;
    }
    bool audio_due() const { return board::kDacBridge && !failed_ && target() == UsbMode::Audio; }
    bool web(bool from_dialog);
    bool web_up() const { return current_ == UsbMode::Web && plugged_; }
    bool web_failed() const { return plugged_ && switch_failed_ && tried_mode_ == UsbMode::Web; }
    void web_quit();
    void set_unit_id(std::string id, std::string why = "")
    {
        unit_id_ = std::move(id);
        id_why_ = std::move(why);
    }
    bool configured() const { return state_ == "CONFIGURED" && !gone_; }
    UsbMode mode() const { return charge_file_ ? UsbMode::Charge : row_; }
    UsbMode row() const { return row_; }
    UsbMode pick() const { return row_ == UsbMode::Storage && ask_ ? UsbMode::Prompt : row_; }
    bool charge_file() const { return charge_file_; }
    bool set_row(UsbMode m, bool user = true, bool ask = false, UsbMode pick = UsbMode::Charge, bool back = false);
    void preset(UsbMode m);
    bool offered() const;
    bool listed() const;
    bool dialog() const { return dialog_; }
    std::string answer() const;
    void keep_playing();
    void audio_answer();
    bool storage(bool from_dialog);
    void set_hold(std::function<bool()> held) { hold_ = std::move(held); }
    bool leave(UsbLeave why);
    bool take(UsbEvent& e);
    bool audio_up() const { return current_ == UsbMode::Audio && !script_holds(); }
    bool failed() const { return failed_; }
    bool switch_failed() const { return switch_failed_ || (mtp_blocked_ && effective() == UsbMode::Mtp); }
    void set_feedback(bool on);
    bool unplugged() const { return gone_ >= 3 || read_state() == "DISCONNECTED"; }
    void set_debug(bool on, bool user);
    void hold_debug() { held_ = true; }
    bool debug() const { return debug_; }
    bool debug_held() const { return held_; }
    bool storage_waits() const { return storage_waits_; }
    bool adb_down() const { return adb_down_; }
    void resumed()
    {
        role_noted_ = false;
        role(true);
    }

private:
    enum class BridgeAt : uint8_t { Rest, Charger, Enter, In, Leave };
    bool bridge_step(UsbMode want);
    void bridge_leave();
    void bridge_failed(const char* why);
    void bridge_new();
    bool bridge_go();

    UsbBridge bridge_;
    BridgeAt bridge_at_ = BridgeAt::Rest;
    int64_t bridge_ms_ = 0, bridge_cable_ = -1, bridge_next_ = 0;
    int bridge_reads_ = 0;
    bool bridge_stuck_ = false, bridge_owed_ = false, bridge_host_ = false, bridge_go_ = false;
    std::function<bool()> mtp_hook_;
    std::function<void()> audio_end_;
    bool mtp_wait_ = false;
    int64_t mtp_ask_at_ = 0;
    void apply();
    bool job_holds() const { return hold_ && hold_(); }
    bool gadget_ready() const;
    bool live() const;
    std::string read_state(bool* up = nullptr) const;
    std::string udc_name() const;
    std::string udc_name(const std::string& name) const;
    UsbMode current() const;
    void gadget(UsbMode to, bool cls);
    int write_set(UsbMode to, bool adb, bool cls);
    int guard(bool on);
    void uac_room();
    int write_functions(UsbMode to, bool adb, bool cls);
    int web_load();
    bool web_bound() const;
    enum class Owner { Read, Hook, Writer };
    int bind_set(UsbMode to, Owner own = Owner::Read);
    int web_refusal() const;
    std::string id_note(UsbMode to) const;
    bool kick_now() const;
    int put_ids(const std::vector<std::pair<const char*, const char*>>& ids);
    int unbind_first(bool& up);
    int link_set(UsbMode to, bool kick, int e);
    void bind_old(UsbMode was, const char* fn, const std::string& udc);
    int cut(UsbMode to, bool up);
    int own_bind(const std::string& udc, bool kick, const char*& by);
    int logged(UsbMode to, int e, int b, const char* by);
    void unbound_check();
    void inquiry(const std::string& path);
    bool names_done();
    void names();
    bool bound() const;
    bool cable_waits() const;
    bool mtp_left();
    bool functions_wait();
    void role(bool again = false);
    void watchdog();
    void feedback();
    UsbMode target() const;
    UsbMode fallback() const;
    void mtp_step();
    int bind_mtp();
    void mtp_failed(const std::string& why);
    std::string links() const;
    void switch_state(UsbMode to, const std::string& why, bool watched);
    void switch_record(const std::string& what);
    std::string serial() const;
    void debug_step();
    void link_step();
    void stuck_step();
    void rebind();
    void adb_spawn(const char* verb);
    void adb_done(int code);
    void debug_rebind();
    bool mark_waits();
    void end_once();
    pid_t running(const char* comm) const;
    bool adb_off_running() const { return off_pending_ || (adb_pid_ > 0 && adb_off_); }
    bool script_holds() const { return board::kUacKind == board::UacKind::Sony && adb_pid_ > 0; }

    UsbPaths p_;
    SdMachine& sd_;
    SysOps& ops_;
    Mtp* mtp_;
    UsbMode row_;
    bool ask_ = true;
    std::string state_;
    int gone_ = 0, online_ = -1;
    struct Look {
        std::string state;
        int online = -1;
        bool bound = false;
        UsbMode mode = UsbMode::Storage;
        bool operator==(const Look& o) const
        {
            return state == o.state && online == o.online && bound == o.bound && mode == o.mode;
        }
    } look_;
    static constexpr int kUsbSteady = 5;
    int steady_ = 0;
    bool dialog_ = false, charge_file_ = false, unplug_error_ = false, failed_ = false, row_set_ = false;
    bool fb_want_ = true, fb_failed_ = false;
    bool plugged_ = false, mtp_blocked_ = false, mtp_noted_ = false, switch_noted_ = false, switch_failed_ = false;
    bool switch_recorded_ = false, left_noted_ = false;
    bool answer_owed_ = false;
    bool names_ = false, inquiry_noted_ = false;
    int fb_written_ = -1;
    int tries_ = 0, watch_ = 0;
    bool enable_failed_ = false;
    int64_t stuck_ms_ = -1, switch_at_ = -1;
    bool stuck_done_ = false;
    bool debug_ = true, want_debug_ = true, held_ = false, off_pending_ = false, adb_off_ = false;
    bool adb_killed_ = false, off_retry_ = false, off_retried_ = false, debug_waits_ = false, mark_waits_ = false;
    bool dac_in_ = false, host_ = false, mtp_over_ = false, rebind_due_ = false;
    bool adb_stopped_ = false;
    const char* adb_verb_ = "";
    bool adb_stash_ = false, host_cfg_ = false, was_bound_ = false, adb_down_ = false, off_owed_ = false;
    bool storage_waits_ = false, storage_failed_ = false, role_noted_ = false;
    std::function<bool()> hold_;
    bool storage_held_ = false;
    int lone_ = 0, adb_polls_ = 0;
    pid_t adb_pid_ = 0, adb_seen_ = 0;
    int64_t adb_at_ = 0;
    UsbMode tried_mode_ = UsbMode::Storage, current_ = UsbMode::Storage;
    std::string unit_id_, id_why_, once_was_;
    std::deque<UsbEvent> ev_;
};

}
