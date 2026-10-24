#include "powerdown.h"

#include <cstdio>

#include "../core/markers.h"
#include "../gfx/present.h"
#include "../ui/app.h"

namespace fd {

Surface PresenterScreen::target() { return p_.draw_target(); }

void PresenterScreen::present(Rect r) { p_.present(r); }

void PresenterScreen::flush() { p_.flush(); }

uint32_t PresenterScreen::seq() const { return p_.posted_seq() + p_.pans(); }

void PowerDown::enter(App& app, bool recovery, int64_t now, bool& lit, int64_t& light_at)
{
    if (recovery)
        mk_.recovery();
    else
        mk_.poweroff();
    app.enter_power_off(recovery, now);
    if (lit && !app.screen_on()) {
        pn_.light_off();
        pn_.sleep(true);
        lit = false;
        light_at = -1;
    }
    if (!lit)
        return;
    Canvas c(s_.target());
    app.render_power(c);
    s_.present(kScreen);
    s_.flush();
    if (light_at >= 0) {
        pn_.light_on();
        light_at = -1;
    }
}

void PowerDown::done()
{
    done_ = true;
    seq_ = s_.seq();
}

bool PowerDown::exit(bool powered_off, bool lit, int64_t light_at)
{
    bool late = done_ && s_.seq() != seq_;
    if (late)
        fprintf(stderr, "funeos: power off: %u frames after the stop sequence\n", s_.seq() - seq_);
    if (!lit)
        pn_.sleep(false);
    pn_.stop();
    if ((!lit && !powered_off) || light_at >= 0)
        pn_.light_on();
    return !late;
}

}
