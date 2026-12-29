#include "powerdown.h"

#include <algorithm>
#include <cstdio>
#include <poll.h>

#include "../core/crash.h"
#include "../core/logevent.h"
#include "../core/markers.h"
#include "../core/prof.h"
#include "../gfx/present.h"
#include "../ui/app.h"
#include "../ui/glroles.h"

namespace fd {

namespace {

constexpr int kStillFrames = 4, kPageFrames = 30;

}

uint32_t PowerDown::seq() const { return p_.posted_seq() + p_.pans(); }

void PowerDown::frames(App& app)
{
    int64_t start = prof::mono_ns() / 1000000, period = std::max<int64_t>(1, p_.period_us() / 1000);
    int64_t most = kGpuBeginMs + (app.style_on() ? kPageFrames : kStillFrames) * period;
    int n = 0;
    mk_.heartbeat();
    for (;;) {
        int64_t a = prof::mono_ns(), t = a / 1000000;
        if (t - start > most) {
            fprintf(stderr, "funeos: power off: frames not settled in %lld ms, owed %d, ready %d\n",
                    (long long)(t - start), (int)app.power_owed(), (int)p_.ready());
            break;
        }
        if (app.power_owed() && p_.claim()) {
            p_.begin_frame(a, -1);
            app.frame(t, p_);
            p_.flip();
            n++;
        }
        if (!app.power_owed() && p_.ready()) {
            log_event("funeos: power off: page in place after %lld ms, %d frames\n", (long long)(t - start), n);
            break;
        }
        if (crash::ended() || app.holds_down())
            break;
        poll(nullptr, 0, (int)period);
    }
    p_.flush();
}

void PowerDown::enter(App& app, bool recovery, int64_t now, bool& lit, int64_t& light_at)
{
    if (!recovery) {
        if (lit) {
            pn_.light_off();
            pn_.sleep(true);
            lit = false;
            light_at = -1;
        }
        mk_.poweroff();
        app.enter_power_off(false, now);
        return;
    }
    mk_.recovery();
    app.enter_power_off(true, now);
    if (lit && !app.screen_on()) {
        pn_.light_off();
        pn_.sleep(true);
        lit = false;
        light_at = -1;
    }
    bool dark = !lit && app.screen_on();
    if (dark)
        pn_.sleep(false);
    else if (!lit)
        return;
    frames(app);
    if (dark || light_at >= 0) {
        pn_.light_on();
        light_at = -1;
    }
    lit = true;
}

void PowerDown::done()
{
    done_ = true;
    seq_ = seq();
}

bool PowerDown::exit(bool powered_off, bool lit, int64_t light_at, bool stay_dark)
{
    bool late = done_ && seq() != seq_;
    if (late)
        fprintf(stderr, "funeos: power off: %u frames after the stop sequence\n", seq() - seq_);
    if (!lit)
        pn_.sleep(false);
    pn_.stop();
    if ((!lit && !powered_off && !stay_dark) || light_at >= 0)
        pn_.light_on();
    return !late;
}

}
