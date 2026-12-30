#include "recoveryrun.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../lib/util.h"
#include "rescuerows.h"
#include "switchwords.h"

namespace fd {

void crash_toast(RecoveryPage& page, bool player, int64_t now)
{
    if (player)
        page.toast("player update crashed 3 times in a row", "pick built in player", now);
    else
        page.toast("fune crashed 3 times in a row", "pick start in safe mode, or use a computer", now);
}

void package_toast(RecoveryPage& page, int64_t now)
{
    page.toast("player update not started", "pick built in player", now);
}

RecoveryRun::~RecoveryRun()
{
    if (worker_.joinable())
        worker_.join();
}

void RecoveryRun::top(const std::string& line, const std::string& confirm, bool player, bool own,
                      const std::string& focus)
{
    top_line_ = line;
    top_confirm_ = confirm;
    top_player_ = player;
    top_own_ = own;
    page_.menu(line, confirm, player, own, focus);
}

void RecoveryRun::left(const std::string& focus, bool player)
{
    top_player_ = player;
    page_.menu(top_line_, top_confirm_, top_player_, top_own_, focus);
    page_.redraw();
}

void RecoveryRun::power_hold(int64_t now)
{
    if (busy())
        return;
    if (page_.list_open() || page_.confirming())
        page_.dismiss(now);
    page_.open_list("power", rescue_power_items(), 0, now);
}

void RecoveryRun::act(RecoveryPage::Act a, int64_t now)
{
    if (done_ || worker_.joinable())
        return;
    if (a == RecoveryPage::Act::Row) {
        bool more = strcmp(page_.rows()[(size_t)page_.focus()].id, "more") == 0;
        page_.menu(top_line_, top_confirm_, top_player_, top_own_, "", more ? page_.part() + 1 : 0);
        return;
    }
    if (a == RecoveryPage::Act::Back && page_.part() > 0) {
        page_.menu(top_line_, top_confirm_, top_player_, top_own_, "", 0);
        return;
    }
    if (a == RecoveryPage::Act::Pick) {
        power_off();
        return;
    }
    if (a == RecoveryPage::Act::Safe && io_.safe) {
        start(Job::Safe, "working", [this] {
            why_ = io_.safe(true);
            line_ = why_.empty() ? write_(BootTarget::Funeos) : "";
            if (!why_.empty() || (!line_.empty() && line_ != kBootSlotReset))
                io_.safe(false);
        });
        return;
    }
    if (a == RecoveryPage::Act::PowerOff) {
        done_ = "funeos.poweroff";
        return;
    }
    if (a == RecoveryPage::Act::BuiltIn && io_.builtin) {
        start(Job::BuiltIn, "working", [this] { result_ = io_.builtin(line_); });
        return;
    }
    if (a == RecoveryPage::Act::Install && io_.install) {
        if (ask_row_ >= 0) {
            page_.set_row(ask_row_, menu_rows_[(size_t)ask_row_].value, menu_rows_[(size_t)ask_row_].asks);
            ins_.go = true;
        } else {
            ins_ = {};
        }
        ask_row_ = -1;
        start(Job::Install, "checking the card", [this] { why_ = io_.install(ins_); });
        return;
    }
    if (a == RecoveryPage::Act::Logs && io_.logs) {
        start(Job::Logs, "copying logs", [this] {
            why_ = io_.logs([this](const char* line) {
                step_ = line;
                if (io_.wake)
                    io_.wake();
            });
        });
        return;
    }
    BootTarget t;
    if (a == RecoveryPage::Act::Funeos)
        t = BootTarget::Funeos;
    else if (a == RecoveryPage::Act::Android)
        t = BootTarget::Android;
    else if (a == RecoveryPage::Act::Fastboot)
        t = BootTarget::Fastboot;
    else
        return;
    booted(t, write_(t), now);
}

void RecoveryRun::booted(BootTarget t, const std::string& why, int64_t now)
{
    if (why.empty() || why == kBootSlotReset) {
        page_.working("restarting");
        if (!why.empty()) {
            page_.toast(boot_target_name(t), why, now);
            hold_toast_ = true;
        }
        done_ = "funeos.reboot";
    } else {
        page_.toast(boot_target_failed(t), why, now);
    }
}

void RecoveryRun::start(Job j, const char* line, std::function<void()> fn)
{
    job_ = j;
    menu_line_ = page_.line();
    menu_rows_ = page_.rows();
    menu_focus_ = page_.focus();
    page_.working(line);
    work_ = line;
    from_ = -1;
    finished_ = false;
    worker_ = std::thread([this, fn = std::move(fn)] {
        fn();
        finished_ = true;
        if (io_.wake)
            io_.wake();
    });
}

void RecoveryRun::menu_back(int64_t now, const std::string& line, const std::string& sub)
{
    page_.menu(menu_line_, menu_rows_, menu_focus_);
    page_.toast(line, sub, now);
}

void RecoveryRun::tick(int64_t now)
{
    if (ask_row_ >= 0 && !worker_.joinable() && !page_.confirming()) {
        page_.set_row(ask_row_, menu_rows_[(size_t)ask_row_].value, menu_rows_[(size_t)ask_row_].asks);
        ask_row_ = -1;
    }
    if (const char* line = step_.exchange(nullptr); line && job_ == Job::Logs) {
        page_.working(line);
        work_ = line;
        from_ = -1;
    }
    if (worker_.joinable() && !finished_.load()) {
        if (from_ < 0) {
            from_ = now;
            secs_ = 0;
        }
        if (int64_t s = (now - from_) / 1000; s > secs_) {
            secs_ = s;
            size_t at = std::min(work_.find(','), work_.size());
            page_.working(work_.substr(0, at) + " " + std::to_string(s) + " s" + work_.substr(at));
        }
        return;
    }
    if (!worker_.joinable())
        return;
    worker_.join();
    Job j = job_;
    job_ = Job::None;
    if (j == Job::Install) {
        if (why_.empty()) {
            page_.working("restarting");
            done_ = "funeos.reboot";
            return;
        }
        if (!ins_.go && !ins_.version.empty())
            for (size_t i = 0; i < menu_rows_.size(); i++)
                if (menu_rows_[i].act == RecoveryPage::Act::Install) {
                    page_.menu(menu_line_, menu_rows_, menu_focus_);
                    std::string ask = (ins_.older ? "install older " : "install ") + ins_.version + "?";
                    page_.set_row((int)i, menu_rows_[i].value, {ask});
                    page_.ask((int)i, now);
                    ask_row_ = (int)i;
                    return;
                }
        menu_back(now, "install failed", why_);
        return;
    }
    if (j == Job::Safe) {
        page_.menu(menu_line_, menu_rows_, menu_focus_);
        if (why_.empty())
            booted(BootTarget::Funeos, line_, now);
        else
            page_.toast("safe mode not started", why_, now);
        return;
    }
    if (j == Job::Logs) {
        const std::string fail = "logs not copied";
        auto head = [&](const char* x) { return why_.rfind(x, 0) == 0; };
        auto has = [&](const char* x) { return why_.find(x) != std::string::npos; };
        if (why_.empty())
            menu_back(now, "logs copied", "in funeos-logs on the card");
        else
            menu_back(now, fail,
                      head("data dir busy") || head("card writer lock held by") ? "try again in a minute"
                      : head("card free ") && has(", the logs need ")            ? "card full"
                      : head("card ") && has(" not mounted rw")                  ? "card read only"
                      : why_ == fail                                             ? ""
                                                                                 : why_);
        return;
    }
    top_player_ = top_player_ && result_ != UpdData::Ok;
    page_.menu(top_line_, top_confirm_, top_player_, top_own_, "bootfuneos");
    if (result_ == UpdData::Ok)
        page_.toast("built in player in use", "boot funeos to use it", now);
    else if (result_ == UpdData::Check)
        page_.toast("data not mounted", "boot funeos to check the storage", now);
    else
        page_.toast("could not switch to the built in player",
                    result_ == UpdData::NotMounted ? "internal storage unreadable" : line_, now);
}

bool RecoveryRun::finish(int64_t now, bool lost)
{
    if (!done_ || (!lost && (page_.animating(now) || (hold_toast_ && page_.toast_visible(now)))))
        return false;
    if (!write_atomic(run_ + "/" + done_, "", 0))
        fprintf(stderr, "funeos: recovery %s/%s not written\n", run_.c_str(), done_);
    return true;
}

HoldRead hold_read(const std::string& text)
{
    HoldRead h;
    size_t nl = text.find('\n');
    std::string first = trim(text.substr(0, nl));
    std::string second = nl == std::string::npos ? "" : trim(text.substr(nl + 1, text.find('\n', nl + 1) - nl - 1));
    size_t digits = second.find_first_not_of("0123456789");
    bool percent = digits > 0 && digits <= 3 && digits + 1 == second.size() && second[digits] == '%';
    if (first == "done") {
        h.end = true;
        h.value = "done";
    } else if (first == "skip") {
        h.end = h.skip = true;
    } else if (first == "copying" && percent && atoi(second.c_str()) <= 100) {
        h.value = std::to_string(atoi(second.c_str())) + "%";
    }
    return h;
}

InstallRun::InstallRun(RecoveryPage& page, Io io, std::string run_dir, int64_t idle_ms)
    : page_(page), io_(std::move(io)), run_(std::move(run_dir)), idle_ms_(idle_ms)
{
}

InstallRun::~InstallRun()
{
    cancel_ = true;
    if (worker_.joinable())
        worker_.join();
}

void InstallRun::start(const UpdRecord& r, const std::string& why, int64_t now)
{
    key_at_ = seen_at_ = now;
    held_at_ = now - kHoldPollMs;
    battery_at_ = now - kBatteryPollMs;
    if (r.state == RecState::Writing) {
        install_form();
        pick();
    } else if (r.reserved[0] & kRecHoldDone) {
        install_form();
    } else {
        hold_form();
    }
    if (!why.empty())
        page_.toast("install failed", why, now);
}

std::vector<std::string> InstallRun::asks() const
{
    if (card_ != upd_card_word(UpdCard::Ready))
        return {};
    return {"install from the card?"};
}

void InstallRun::hold_form()
{
    using A = RecoveryPage::Act;
    form_ = Form::Hold;
    page_.menu("waiting for the computer",
               {{"", "computer backup", A::None, {}, "waiting", {"waiting", "100%"}},
                {"", "skip backup", A::Skip, {"skip the backup?"}},
                {"", "power off", A::PowerOff, {}}},
               0);
}

void InstallRun::install_form()
{
    using A = RecoveryPage::Act;
    form_ = Form::Install;
    std::vector<std::string> words;
    for (UpdCard c : {UpdCard::Ready, UpdCard::NoCard, UpdCard::NoFile, UpdCard::Other, UpdCard::NotSigned,
                      UpdCard::Unreadable})
        words.push_back(upd_card_word(c));
    page_.menu(io_.slot ? io_.slot() : "",
               {{"", "install fune", A::Install, asks(), card_, words},
                {"", "boot android", A::Android, {kSwitchAndroid}, {}, {}, kSwitchAndroidA105Body},
                {"", "reboot to fastboot", A::Fastboot, {}},
                {"", "power off", A::PowerOff, {}}},
               0);
    seen_once_ = false;
}

void InstallRun::end_hold()
{
    std::string w = io_.hold_end ? io_.hold_end() : "";
    if (!w.empty())
        fprintf(stderr, "funeos: recovery hold end not written, %s\n", w.c_str());
    if (io_.say)
        io_.say("card checking");
    install_form();
}

void InstallRun::run_job(Job j, std::function<void()> fn)
{
    job_ = j;
    finished_ = false;
    worker_ = std::thread([this, fn = std::move(fn)] {
        fn();
        finished_ = true;
        if (io_.wake)
            io_.wake();
    });
}

void InstallRun::pick()
{
    {
        std::lock_guard<std::mutex> g(m_);
        screen_ = UpdScreen{};
        fresh_ = on_ = off_ = false;
    }
    power_ = false;
    want_pick_ = false;
    sleep(false);
    form_ = Form::Status;
    if (io_.status)
        io_.status({"checking the card"});
    run_job(Job::Pick, [this] { end_ = io_.pick ? io_.pick(why_) : UpdEnd::Stop; });
}

void InstallRun::done_job(int64_t now)
{
    worker_.join();
    Job j = job_;
    job_ = Job::None;
    finished_ = false;
    if (done_)
        return;
    if (j == Job::Seen) {
        seen_at_ = now;
        if (seen_once_ && result_ == seen_) {
            if (want_pick_)
                pick();
            return;
        }
        seen_once_ = true;
        seen_ = result_;
        run_job(Job::Check, [this] { result_ = io_.check ? io_.check() : upd_card_word(UpdCard::Unreadable); });
        return;
    }
    if (j == Job::Check) {
        card_ = result_;
        seen_at_ = now;
        if (io_.say)
            io_.say(card_ == upd_card_word(UpdCard::Ready) ? "card ok" : "card " + card_);
        if (want_pick_ && card_ == upd_card_word(UpdCard::Ready)) {
            pick();
            return;
        }
        if (want_pick_) {
            want_pick_ = false;
            install_form();
            page_.toast("install failed", card_, now);
            return;
        }
        if (form_ == Form::Install)
            page_.set_row(0, card_, asks());
        return;
    }
    if (end_ == UpdEnd::Reboot || end_ == UpdEnd::PowerOff) {
        done_ = end_ == UpdEnd::Reboot ? "funeos.reboot" : "funeos.poweroff";
        return;
    }
    if (end_ == UpdEnd::Stop) {
        stop_ = true;
        return;
    }
    sleep(false);
    install_form();
    battery_at_ = now - kBatteryPollMs;
    page_.toast("install failed", why_.empty() ? "boot setting not saved" : why_, now);
}

void InstallRun::target(RecoveryPage::Act a, int64_t now)
{
    using A = RecoveryPage::Act;
    std::string why = io_.write ? io_.write(a) : "boot setting not saved";
    if (!why.empty()) {
        const char* what = a == A::Android ? "boot android" : a == A::Fastboot ? "reboot to fastboot" : "power off";
        page_.toast(std::string(what) + " failed", why, now);
        return;
    }
    if (a == A::PowerOff) {
        done_ = "funeos.poweroff";
        return;
    }
    page_.working("restarting");
    done_ = "funeos.reboot";
}

void InstallRun::sleep(bool on)
{
    if (dark_ == on)
        return;
    dark_ = on;
    if (io_.sleep)
        io_.sleep(on);
    if (!on)
        page_.redraw();
}

bool InstallRun::key(const Event& e, int64_t now)
{
    key_at_ = now;
    if (job_ == Job::Pick) {
        if (e.kind == Ev::PowerTap)
            power_ = true;
        return true;
    }
    if (!dark_)
        return false;
    sleep(false);
    return true;
}

void InstallRun::act(RecoveryPage::Act a, int64_t now)
{
    using A = RecoveryPage::Act;
    if (busy() || a == A::None)
        return;
    if (form_ == Form::Hold) {
        if (a == A::Skip) {
            if (io_.skipped)
                io_.skipped();
            end_hold();
        } else if (a == A::PowerOff) {
            target(a, now);
        }
        return;
    }
    if (form_ != Form::Install)
        return;
    if (a == A::Install && card_ != upd_card_word(UpdCard::Ready)) {
        page_.toast("install failed", card_.empty() ? "checking the card" : card_, now);
    } else if (a == A::Install && job_ != Job::None) {
        want_pick_ = true;
        form_ = Form::Status;
        if (io_.status)
            io_.status({"checking the card"});
    } else if (a == A::Install) {
        pick();
    } else if (a == A::Android || a == A::Fastboot || a == A::PowerOff) {
        target(a, now);
    }
}

void InstallRun::tick(int64_t now)
{
    bool ended = job_ != Job::None && finished_.load();
    UpdShow s;
    bool got, on, off;
    {
        std::lock_guard<std::mutex> g(m_);
        s = shown_;
        got = fresh_;
        on = on_;
        off = off_;
        fresh_ = on_ = off_ = false;
    }
    if (job_ == Job::Pick) {
        if (got && io_.status)
            io_.status(s);
        if (off)
            sleep(true);
        if (on)
            sleep(false);
    }
    if (ended)
        done_job(now);
    if (busy())
        return;
    bool form = form_ == Form::Hold || form_ == Form::Install;
    if (form_ == Form::Hold && now - held_at_ >= kHoldPollMs) {
        held_at_ = now;
        HoldRead h = hold_read(io_.backup ? io_.backup() : "");
        if (h.end)
            end_hold();
        else
            page_.set_row(0, h.value, {});
    }
    if (form_ == Form::Install && job_ == Job::None && now - seen_at_ >= (seen_once_ ? kInstallCardMs : 0)) {
        seen_at_ = now;
        run_job(Job::Seen, [this] { result_ = io_.seen ? io_.seen() : ""; });
    }
    if (form && now - battery_at_ >= kBatteryPollMs) {
        battery_at_ = now;
        int cap = io_.capacity ? io_.capacity() : -1;
        if (cap >= 0 && cap < kInstallLowBattery && !(io_.charger && io_.charger())) {
            sleep(false);
            form_ = Form::Status;
            page_.status_page("recovery", "battery low, powering off", {});
            std::string w = io_.write ? io_.write(RecoveryPage::Act::PowerOff) : "";
            if (!w.empty())
                fprintf(stderr, "funeos: recovery low battery power off, %s\n", w.c_str());
            done_ = "funeos.poweroff";
            return;
        }
    }
    if (form && !dark_ && now - key_at_ >= idle_ms_)
        sleep(true);
}

bool InstallRun::finish(int64_t now, bool lost)
{
    if (stop_)
        return true;
    if (!done_ || (!lost && !dark_ && page_.animating(now)))
        return false;
    if (!write_atomic(run_ + "/" + done_, "", 0))
        fprintf(stderr, "funeos: recovery %s/%s not written\n", run_.c_str(), done_);
    return true;
}

int64_t InstallRun::wake_at(int64_t now) const
{
    int64_t at = -1;
    auto take = [&at](int64_t t) { at = at < 0 ? t : std::min(at, t); };
    if (busy())
        return at;
    bool form = form_ == Form::Hold || form_ == Form::Install;
    if (form_ == Form::Hold)
        take(held_at_ + kHoldPollMs);
    if (form_ == Form::Install && job_ == Job::None)
        take(seen_once_ ? seen_at_ + kInstallCardMs : now);
    if (form)
        take(battery_at_ + kBatteryPollMs);
    if (form && !dark_)
        take(key_at_ + idle_ms_);
    return at;
}

void InstallRun::show(const UpdShow& s)
{
    std::lock_guard<std::mutex> g(m_);
    shown_ = s;
    fresh_ = true;
    on_ = screen_.show(s) || on_;
    if (io_.wake)
        io_.wake();
}

void InstallRun::screen_off()
{
    std::lock_guard<std::mutex> g(m_);
    off_ = screen_.dark() || off_;
    if (io_.wake)
        io_.wake();
}

bool InstallRun::power() { return power_.exchange(false) || cancel_.load(); }

ChargeWait::End ChargeWait::read(int64_t now, int capacity, int64_t microvolts, bool usb)
{
    if (t0_ < 0)
        t0_ = now;
    if (same_at_ < 0 || capacity != cap_)
        same_at_ = now;
    cap_ = capacity;
    if (capacity >= 0)
        unread_at_ = -1;
    else if (unread_at_ < 0)
        unread_at_ = now;
    unplugged_ = usb ? 0 : unplugged_ + 1;
    if (unplugged_ >= 2)
        return End::PowerOff;
    if (!usb)
        return End::None;
    bool volt = microvolts >= kVoltMin, ran = now - t0_ >= kMinMs;
    if (ran && volt && capacity >= floor_)
        return End::Reboot;
    if (ran && volt && capacity >= 0 && now - same_at_ >= kStuckMs)
        return End::Reboot;
    if (capacity < 0 && now - unread_at_ >= kStuckMs)
        return End::Reboot;
    return End::None;
}

ChargeWait::End ChargeWait::key(int64_t now, bool power)
{
    shown_at_ = now;
    return power && cap_ >= kKeyFloor ? End::Reboot : End::None;
}

void show_update(RecoveryPage& page, const UpdShow& s, const char* title)
{
    std::vector<std::pair<std::string, std::string>> rows;
    if (s.capacity >= 0 || s.unread) {
        std::string cap = std::to_string(s.capacity) + "%, needs " + std::to_string(s.floor) + "%";
        rows.push_back({"battery", s.unread ? "unreadable" : cap});
        rows.push_back({"charger", "plug in to go on"});
    } else if (s.writes) {
        rows.push_back({"do not power off", ""});
    }
    if (s.key != UpdKey::Nothing || !s.writes)
        rows.push_back({"power key", s.key == UpdKey::Cancels     ? "cancels"
                                     : s.key == UpdKey::PowersOff ? "powers off"
                                     : s.key == UpdKey::Back      ? "back to the menu"
                                                                  : "does nothing"});
    page.status_page(title, s.status, rows);
}

void show_charge_wait(RecoveryPage& page, int capacity, int floor)
{
    show_update(page, {"waiting for charge", UpdKey::Cancels, false, capacity, floor, capacity < 0}, "installing");
}

}
