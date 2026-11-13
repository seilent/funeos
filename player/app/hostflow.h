#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <sys/types.h>
#include <vector>

#include "ctl.h"
#include "keep.h"

namespace fd {

struct HostHooks {
    std::function<bool()> in_front, blanked, layer_shell, playing, prompt_up, mini_fade;
    std::function<void(bool)> layer, pad_blank, regate;
    std::function<void()> pause, cancel_prompt, pad_hide, cancel_touch, bt_background;
    std::function<void(const std::string&, bool)> prompt;
    std::function<void(const char*)> toast;
    std::function<pid_t(const std::vector<std::string>&)> spawn;
};

class HostFlow {
public:
    enum class Asked : uint8_t { None, Keep, Close };
    enum Pick { kNone = 0, kClose = 1, kKeep = 2, kCancel = 3 };

    HostFlow(KeepMarker& keep, SwitchGuard& guard, HostHooks hooks, std::string leave_cmd)
        : keep_(keep), guard_(guard), h_(std::move(hooks)), leave_cmd_(std::move(leave_cmd))
    {
    }

    std::string ctl(const CtlReq& q, int64_t now);
    void after_reply(int64_t now);
    void pick(int k, int64_t now);
    void mini_close(int64_t now);
    void mini_hide();
    void edge(bool behind, int64_t now);
    void child(pid_t pid, int status);
    void reap();
    void tick(int64_t now);
    void reply_lost() { prompt_due_ = false; }
    int64_t next_at() const
    {
        int64_t t = close_ok_at_ >= 0 ? close_ok_at_ + kCloseExitMs + 1 : -1;
        return pause_at_ >= 0 && (t < 0 || pause_at_ < t) ? pause_at_ : t;
    }

    bool exit_wanted() const { return exit_; }
    bool overlay_on() const { return overlay_; }
    Asked asked() const { return asked_; }
    pid_t leave_pid() const { return pid_; }
    const std::string& target() const { return prompt_target_; }

private:
    void show(bool on);
    void not_switched();
    void ask(Asked a, int64_t now);
    void lift(int64_t now);
    void park();

    KeepMarker& keep_;
    SwitchGuard& guard_;
    HostHooks h_;
    std::string leave_cmd_, prompt_target_, asked_target_;
    Asked asked_ = Asked::None;
    pid_t pid_ = -1;
    std::vector<pid_t> strays_;
    int64_t close_ok_at_ = -1, blank_at_ = -1, menu_at_ = -1, pause_at_ = -1;
    bool overlay_ = false, prompt_due_ = false, exit_ = false;
    bool menu_ = false, menu_seen_ = false, lit_ = false, pause_owed_ = false;
};

}
