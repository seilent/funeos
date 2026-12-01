#include "powerdown.h"

#include <cstdio>
#include <type_traits>

#include "../core/markers.h"
#include "../core/prof.h"
#include "../gfx/present.h"
#include "../ui/app.h"

namespace fd {

Surface PresenterScreen::target() { return p_.draw_target(); }

void PresenterScreen::present(Rect r) { p_.present(r); }

void PresenterScreen::flush() { p_.flush(); }

void PresenterScreen::begin_frame()
{
#ifdef FD_GL
    p_.begin_frame(prof::mono_ns(), -1);
#else
    if constexpr (std::is_same_v<Presenter, RotPresenter>)
        p_.begin_frame(prof::mono_ns(), -1);
#endif
}

uint32_t PresenterScreen::seq() const { return p_.posted_seq() + p_.pans(); }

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
    if (dark) {
        pn_.sleep(false);
        s_.begin_frame();
    } else if (!lit) {
        return;
    }
    Canvas c(s_.target());
    app.render_power(c);
    s_.present(kScreen);
    s_.flush();
    if (dark || light_at >= 0) {
        pn_.light_on();
        light_at = -1;
    }
    lit = true;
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
