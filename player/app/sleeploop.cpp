#include "sleeploop.h"

#include "../board/board.h"
#include "../core/input.h"
#include "../core/log.h"
#include "../link/server.h"
#include "../sys/sleep.h"
#include "../sys/sleeprun.h"
#include "../ui/app.h"

namespace fd {

SleepLoop::SleepLoop(App& app, SleepRun& run, Sleeper& sleeper, Input& in, LinkServer* link,
                     std::function<int64_t()> clock, std::function<bool()> cable, std::function<int64_t()> look)
    : app_(app), run_(run), sleeper_(sleeper), in_(in), link_(link), clock_(std::move(clock)), cable_(std::move(cable)),
      look_(std::move(look))
{
}

bool SleepLoop::busy() const { return run_.active() || menu_wait_; }

bool SleepLoop::ride(int64_t now)
{
    if (!board::kBtRidesSleep || !link_ || !link_->has_session() || app_.bt_audio_holds())
        return false;
    bool due = app_.screen_on() ? tty_at_ < 0 || now - tty_at_ >= kSleepTtyReadMs : !run_.active();
    if (due) {
        tty_ = sleeper_.tty_wake();
        tty_at_ = now;
    }
    return tty_;
}

bool SleepLoop::start(int64_t now, bool menu, bool playing)
{
    const SleepFacts& f = app_.sleep_facts();
    if (!run_.ready(now))
        return false;
    int64_t ms = app_.sleep_alarm_ms(now, &timer_), look = look_();
    looks_ = look >= 0 && (ms < 0 || look < ms);
    if (looks_) {
        ms = look;
        timer_ = false;
    }
    SleepMode mode = f.lpa_on && playing ? SleepMode::Play : SleepMode::Idle;
    if (!run_.start(now, ms < 0 ? -1 : now + ms, f.flag, mode, f.ride))
        return false;
    if (link_)
        link_->web_disarm();
    menu_ = menu;
    reset_held();
    return true;
}

void SleepLoop::reset_held()
{
    held_from_ = -1;
    held_at_ = INT64_MIN / 2;
    held_ = 0;
}

void SleepLoop::held(int64_t now, SleepBlock b)
{
    static_assert(int(SleepBlock::Input) < 32, "held reasons");
    if (b == SleepBlock::None || b == SleepBlock::Board || b == SleepBlock::PowerOff || b == SleepBlock::ScreenOn ||
        b == SleepBlock::Wait || b == SleepBlock::Input || !log_info_on()) {
        held_from_ = -1;
        return;
    }
    if (held_from_ < 0)
        held_from_ = now;
    uint32_t bit = 1u << int(b);
    if (now - held_from_ < kSleepGateLogMs || now - held_at_ < kSleepGateLogMs || (held_ & bit))
        return;
    sleeper_.log(std::string("gate ") + sleep_block_name(b) + " held");
    held_ |= bit;
    held_at_ = now;
}

void SleepLoop::menu_entry(int64_t now, bool playing)
{
    SleepBlock b = app_.sleep_ready(now, true);
    bool kept = b == SleepBlock::Wait || b == SleepBlock::Start || b == SleepBlock::Hot ||
                (board::kSleepAuto &&
                 (b == SleepBlock::Display || b == SleepBlock::Wifi || b == SleepBlock::Scan));
    if (b == SleepBlock::None) {
        linked_ = false;
        if constexpr (!board::kBtRidesSleep)
            pending_ = false;
        start(now, true, playing);
    } else if (b == SleepBlock::Copy || kept || (pending_ && b == SleepBlock::Link)) {
        if (!linked_)
            sleeper_.log(std::string("gate ") + sleep_block_name(b));
        linked_ = true;
        pending_ = true;
    } else {
        sleeper_.log(std::string("gate ") + sleep_block_name(b));
        pending_ = false;
    }
}

void SleepLoop::pend(const SleepWake& w)
{
    bool other = w.end == SleepEnd::Aborted || (w.end == SleepEnd::Retry && !w.bt) ||
                 (w.end == SleepEnd::Jack && !w.play && w.slept_ms < kSleepShortMs);
    others_ = other ? others_ + 1 : 0;
    if (w.end == SleepEnd::Rtc || w.end == SleepEnd::Other || others_ > kSleepFails)
        pending_ = false;
}

SleepWake SleepLoop::step(int64_t now, const SleepFacts& facts, bool playing)
{
    SleepWake w = turn(now, facts, playing);
    SleepFacts f = app_.sleep_facts();
    f.menu_wait = menu_wait_;
    f.menu_pending = pending_;
    f.running = run_.active();
    app_.set_sleep_facts(f);
    return w;
}

SleepWake SleepLoop::turn(int64_t now, const SleepFacts& facts, bool playing)
{
    SleepFacts f = facts;
    f.ride = ride(now);
    if (light_at_ >= 0 && (app_.screen_on() || in_.key_edges() != keys_)) {
        light_at_ = -1;
    } else if (light_at_ >= 0 && now >= light_at_) {
        light_at_ = -1;
        in_.after_wake(clock_());
        app_.sleep_light(now);
    } else if (light_at_ >= 0) {
        in_.wait_key(light_at_);
    }
    f.input_at = in_.deadline();
    f.key_down = !in_.all_up();
    f.menu_wait = menu_wait_;
    f.menu_pending = pending_;
    f.running = run_.active();
    app_.set_sleep_facts(f);
    if (app_.screen_on()) {
        run_.screen_on();
        menu_wait_ = pending_ = false;
        reset_held();
    }
    if (app_.take_menu_sleep()) {
        menu_wait_ = true;
        pending_ = board::kBtRidesSleep;
        linked_ = false;
        others_ = 0;
    }
    bool keyed = f.input_at > now;
    if (menu_wait_ && !run_.active() && in_.all_up() && !keyed) {
        menu_wait_ = false;
        menu_entry(now, playing);
    } else if (pending_ && !menu_wait_ && !run_.active() && !app_.screen_on() && !keyed) {
        menu_entry(now, playing);
    } else if (!run_.active() && !app_.screen_on()) {
        if constexpr (board::kRadioRestMs >= 0)
            run_.rest(app_.radio_rests(now), app_.jack_plays_dark());
        SleepBlock b = app_.sleep_ready(now, false);
        if (b == SleepBlock::None)
            start(now, false, playing);
        else if (app_.sleep_log_due(b, now))
            sleeper_.log(std::string("gate ") + sleep_block_name(b));
        if (board::kSleepAuto && b != SleepBlock::None && b != SleepBlock::Wait && b != SleepBlock::Alarm &&
            b != SleepBlock::Display && b != SleepBlock::Input)
            run_.let_up();
        held(now, b);
    } else if (run_.active()) {
        SleepWake w = run_.tick(now, app_.sleep_ready(now, menu_));
        int64_t t = clock_();
        bool pass = sleep_key_passes(w.end) && !w.play;
        w.ask = w.end == SleepEnd::Other && !w.play && (!pass || w.unread);
        if (w.ask) {
            keys_ = in_.key_edges();
            light_at_ = t + kSleepLightMs;
            in_.wait_key(light_at_);
        } else if (w.end == SleepEnd::Key && !w.play && !pass) {
            in_.after_wake(t);
        } else if (pass || w.end == SleepEnd::Key || w.key) {
            in_.wait_key(t + kSleepKeyWaitMs);
            if (w.code > 0)
                in_.resume_key(w.code, t + kSleepKeyWaitMs);
        }
        app_.sleep_woke(w, w.end == SleepEnd::Rtc && cable_(), timer_, t);
        if (w.end != SleepEnd::None) {
            if (board::kSleepAuto && menu_ && (w.end == SleepEnd::Bound || w.end == SleepEnd::Jack))
                pending_ = true;
            bool again = menu_ && looks_ && w.end == SleepEnd::Rtc;
            menu_ = false;
            if (again) {
                pending_ = true;
                in_.wait_key(t + kSleepLookMs);
            } else if (pending_) {
                pend(w);
            }
        }
        return w;
    }
    return {};
}

}
