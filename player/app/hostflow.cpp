#include "hostflow.h"

#include <cerrno>
#include <sys/wait.h>

namespace fd {

void HostFlow::show(bool on)
{
    if (on == overlay_)
        return;
    overlay_ = on;
    h_.layer(on);
}

void HostFlow::not_switched()
{
    guard_.end();
    if (asked_ == Asked::Keep && h_.in_front()) {
        keep_.remove();
        h_.toast("could not switch apps");
    } else if (asked_ == Asked::Close) {
        h_.toast("could not switch apps");
    }
    asked_ = Asked::None;
    close_ok_at_ = -1;
}

void HostFlow::ask(Asked a, int64_t now)
{
    asked_ = a;
    asked_target_ = prompt_target_;
    if (pid_ > 0)
        strays_.push_back(pid_);
    pid_ = h_.spawn(leave_argv(leave_cmd_, prompt_target_));
    if (pid_ < 0) {
        not_switched();
        return;
    }
    guard_.start(prompt_target_, now);
}

void HostFlow::lift(int64_t now)
{
    menu_ = false;
    if (pause_owed_)
        pause_at_ = now + kPauseOwedMs;
}

void HostFlow::park()
{
    pause_owed_ = false;
    pause_at_ = -1;
    if (!keep_.valid() && h_.playing())
        h_.pause();
    h_.bt_background();
}

std::string HostFlow::ctl(const CtlReq& q, int64_t now)
{
    switch (q.cmd) {
    case CtlCmd::Overlay:
        if (menu_ && (lit_ || now - menu_at_ <= kBlankStaleMs))
            return "refused menu";
        if (menu_)
            lift(now);
        if (h_.blanked() && now - blank_at_ <= kBlankStaleMs)
            return "refused blanked";
        if (h_.blanked())
            h_.pad_blank(false);
        if (overlay_) {
            if (!h_.mini_fade || !h_.mini_fade())
                show(false);
            return "ok";
        }
        if (h_.in_front())
            return "refused in front";
        if (!keep_.valid())
            return "refused no marker";
        if (!h_.layer_shell())
            return "refused no layer shell";
        show(true);
        return "ok";
    case CtlCmd::Hide:
        show(false);
        h_.pad_hide();
        return "ok";
    case CtlCmd::Blank:
        show(false);
        h_.pad_blank(true);
        blank_at_ = now;
        if (pause_owed_)
            park();
        return "ok";
    case CtlCmd::Wake:
        h_.pad_blank(false);
        if (q.lit && menu_seen_) {
            menu_ = lit_ = true;
            pause_at_ = -1;
            show(false);
            h_.regate(overlay_);
        } else if (!q.lit) {
            menu_seen_ = lit_ = false;
            lift(now);
        }
        return "ok";
    case CtlCmd::Menu:
        menu_ = menu_seen_ = true;
        menu_at_ = now;
        pause_at_ = -1;
        show(false);
        h_.pad_hide();
        h_.cancel_touch();
        h_.regate(overlay_);
        return "ok";
    case CtlCmd::Leave:
        if (q.late)
            return "refused late";
        if (asked_ != Asked::None) {
            guard_.end();
            asked_ = Asked::None;
            close_ok_at_ = -1;
            return "refused busy";
        }
        if (!h_.in_front())
            return "refused not in front";
        prompt_target_ = q.target;
        prompt_due_ = true;
        return "ok";
    case CtlCmd::Switched:
        if (asked_ != Asked::None && q.target == asked_target_) {
            if (q.result != SwitchResult::Ok) {
                not_switched();
            } else if (asked_ == Asked::Keep) {
                guard_.end();
                asked_ = Asked::None;
            } else {
                guard_.end();
                close_ok_at_ = now;
            }
        }
        return "ok";
    case CtlCmd::Unknown:
        break;
    }
    return "refused unknown";
}

void HostFlow::after_reply(int64_t)
{
    if (!prompt_due_)
        return;
    prompt_due_ = false;
    h_.prompt(prompt_target_, h_.playing());
}

void HostFlow::pick(int k, int64_t now)
{
    if (asked_ != Asked::None)
        return;
    if (k == kClose) {
        h_.pause();
        keep_.remove();
        ask(Asked::Close, now);
    } else if (k == kKeep && keep_.write()) {
        ask(Asked::Keep, now);
    } else if (k == kKeep) {
        h_.toast("could not switch apps");
    }
}

void HostFlow::mini_close(int64_t)
{
    if (asked_ != Asked::None) {
        h_.toast("switching");
        return;
    }
    h_.pause();
    keep_.remove();
    show(false);
    exit_ = true;
}

void HostFlow::mini_hide() { show(false); }

void HostFlow::edge(bool behind, int64_t)
{
    if (behind) {
        if (h_.prompt_up())
            h_.cancel_prompt();
        if (menu_)
            pause_owed_ = true;
        else
            park();
        return;
    }
    pause_owed_ = false;
    pause_at_ = -1;
    if (!lit_)
        menu_ = false;
    show(false);
    keep_.remove();
}

void HostFlow::child(pid_t pid, int status)
{
    if (pid != pid_ || pid < 0)
        return;
    pid_ = -1;
    bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    if (!ok && asked_ != Asked::None && close_ok_at_ < 0)
        not_switched();
}

void HostFlow::reap()
{
    for (size_t i = strays_.size(); i-- > 0;) {
        int st = 0;
        pid_t r = waitpid(strays_[i], &st, WNOHANG);
        if (r == strays_[i] || (r < 0 && errno == ECHILD))
            strays_.erase(strays_.begin() + (long)i);
    }
}

void HostFlow::tick(int64_t now)
{
    if (pause_at_ >= 0 && now >= pause_at_)
        park();
    if (guard_.expired(now))
        not_switched();
    if (close_ok_at_ >= 0 && now - close_ok_at_ > kCloseExitMs)
        not_switched();
    else if (close_ok_at_ >= 0 && !h_.in_front())
        exit_ = true;
}

}
