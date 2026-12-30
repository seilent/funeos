#pragma once
#include <cstdio>
#include <string>

#include "../ui/app.h"
#include "stats.h"

namespace fd {

inline const char* stats_word(App& app, int64_t now)
{
    if (app.overlay() == Over::Volume)
        return app.mv_behind() ? "vol-mv" : app.saver_behind() ? "vol-saver" : "vol";
    if (app.overlay() == Over::PullDown)
        return app.mv_under() ? "pd-mv" : "pd";
    if (app.overlay() != Over::None) {
        bool m = app.overlay_moving();
        if (app.mv_under()) {
            if (app.overlay() == Over::Sheet)
                return m ? "t12-mv" : "t12-mv-settled";
            if (app.overlay() == Over::Dialog)
                return m ? "t13-mv" : "t13-mv-settled";
            if (app.overlay() == Over::Keyboard)
                return m ? "kb-mv" : "kb-mv-settled";
            return m ? "t14-mv" : "t14-mv-settled";
        }
        if (app.overlay() == Over::Sheet)
            return m ? "t12" : "t12-settled";
        if (app.overlay() == Over::Dialog)
            return m ? "t13" : "t13-settled";
        if (app.overlay() == Over::Keyboard)
            return m ? "kb" : "kb-settled";
        return m ? "t14" : "t14-settled";
    }
    const Saver& sv = app.saver();
    if (app.wake_live())
        return "saver-wake";
    if (app.mv_moves())
        return "move-mv";
    if (sv.visible(now) && !sv.shown())
        return "saver-fade";
    if (sv.visible(now)) {
        if (now < sv.first_at())
            return "saver-start";
        Saver::Stage g = sv.stage(now);
        if (g == Saver::Stage::Scene)
            return "saver";
        if (g == Saver::Stage::In || g == Saver::Stage::Hold || g == Saver::Stage::Out || g == Saver::Stage::Black)
            return "saver-interlude";
        return "saver-scene";
    }
    if (app.phase() == Phase::Home && app.style_on())
        return "style";
    bool home = app.phase() == Phase::Home || app.phase() == Phase::HomeEnter || app.phase() == Phase::HomeExit;
    if (home && app.pan_ending(now))
        return "qp-pan-end";
    if (home && app.pan_shown())
        return App::kPanLabel;
    if (app.phase() == Phase::Home && app.sprites_stale())
        return "qp-pan-end";
    if (app.toast_visible())
        return "toast";
    if (app.phase() == Phase::Np)
        return app.now_playing().moving(now) ? "nowplaying" : "nowplaying-tick";
    if (app.phase() == Phase::Page && app.top() == PageId::Hub)
        return app.hub().pane().moving() ? "list" : "hub";
    if (app.phase() == Phase::Page)
        return app.page_name();
    return phase_name(app.phase());
}

inline std::string stats_label(App& app, int64_t now) { return stats_word(app, now); }

inline uint8_t np_motion_label(App& app, int64_t now)
{
    const NowPlaying& np = app.now_playing();
    if (np.backdrop_fading(now))
        return kMoveT10;
    if (np.slide_live() || np.slide_busy())
        return kMoveSlide;
    if (np.press_moving(now))
        return kMovePress;
    if (np.idle_moving(now))
        return kMoveF5;
    if (np.art_ramping(now))
        return kMoveArt;
    if (np.lyr_moving(now) || np.words_moving())
        return kMoveLyr;
    if (np.dim_moving(now))
        return kMoveDim;
    return kMoveOther;
}

inline int state_fill(App& app, char* buf, size_t cap)
{
    const char* over = "none";
    switch (app.overlay()) {
    case Over::None:
        break;
    case Over::Sheet:
        over = "sheet";
        break;
    case Over::Dialog:
        over = "dialog";
        break;
    case Over::Jump:
        over = "jump";
        break;
    case Over::Volume:
        over = "volume";
        break;
    case Over::Keyboard:
        over = "keyboard";
        break;
    case Over::PullDown:
        over = app.pulldown().editing() ? "pulledit" : "pulldown";
        break;
    case Over::Guard:
        over = "guard";
        break;
    case Over::Adjust:
        over = "adjust";
        break;
    case Over::Picker:
        over = "picker";
        break;
    }
    const char* win = "none";
    switch (app.bt_page().window()) {
    case BtWindow::None:
        break;
    case BtWindow::Receiver:
        win = "receiver";
        break;
    case BtWindow::Source:
        win = "source";
        break;
    case BtWindow::Companion:
        win = "companion";
        break;
    case BtWindow::Both:
        win = "both";
        break;
    }
    char bp[16] = "-";
    const char* phone = "-";
    if (app.at_top(PageId::Bt)) {
        snprintf(bp, sizeof bp, "%d", app.bt_page().pivot());
        phone = app.bt_page().phone_up() ? "on" : "off";
    }
    int n = snprintf(buf, cap,
                     "page %s phase %s overlay %s pivot %d settings %d screen %s saver %s qp %s web %s btpivot %s btwin "
                     "%s btphone %s%s",
                     app.page_name(), phase_name(app.phase()), over, app.hub().pivot(), app.settings_page().pivot(),
                     app.screen_on() ? "on" : "off", app.saver_shown() ? "on" : "off",
                     app.quickplay_front() ? "front" : "rest", app.web_track() ? "on" : "off", bp, win, phone,
                     app.usb_asked() ? " ask usb" : "");
    if (n < 0)
        return n;
    size_t at = (size_t)n < cap ? (size_t)n : cap;
    Rect mr = app.menu_rect();
    int m = mr.empty() ? snprintf(buf ? buf + at : nullptr, cap - at, " rect -\n")
                       : snprintf(buf ? buf + at : nullptr, cap - at, " rect %d %d %d %d\n", mr.x0, mr.y0, mr.x1, mr.y1);
    return m < 0 ? m : n + m;
}

inline std::string state_line(App& app)
{
    char buf[512];
    int n = state_fill(app, buf, sizeof buf);
    return n < 0 ? std::string() : std::string(buf, (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1);
}

}
