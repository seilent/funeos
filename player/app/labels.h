#pragma once
#include <string>

#include "../ui/app.h"
#include "stats.h"

namespace fd {

inline std::string stats_label(App& app, int64_t now)
{
    if (app.overlay() == Over::Volume)
        return app.mv_behind() ? "vol-mv" : app.saver_behind() ? "vol-saver" : "vol";
    if (app.overlay() == Over::PullDown)
        return "pd";
    if (app.overlay() != Over::None) {
        std::string k = app.overlay() == Over::Sheet      ? "t12"
                        : app.overlay() == Over::Dialog   ? "t13"
                        : app.overlay() == Over::Keyboard ? "kb"
                                                          : "t14";
        return app.overlay_moving() ? k : k + "-settled";
    }
    const Saver& sv = app.saver();
    if (app.wake_live())
        return "saver-wake";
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
    if (np.lyr_moving(now))
        return kMoveLyr;
    if (np.dim_moving(now))
        return kMoveDim;
    return kMoveOther;
}

inline std::string state_line(App& app)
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
        over = "pulldown";
        break;
    case Over::Guard:
        over = "guard";
        break;
    case Over::Adjust:
        over = "adjust";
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
    }
    std::string state = std::string("page ") + app.page_name() + " phase " + phase_name(app.phase()) + " overlay " +
                        over + " pivot " + std::to_string(app.hub().pivot()) + " settings " +
                        std::to_string(app.settings_page().pivot()) + " screen " + (app.screen_on() ? "on" : "off") +
                        " saver " + (app.saver_shown() ? "on" : "off") + " qp " +
                        (app.quickplay_front() ? "front" : "rest") + " web " + (app.web_track() ? "on" : "off") +
                        " btpivot " + (app.top() == PageId::Bt ? std::to_string(app.bt_page().pivot()) : "-") +
                        " btwin " + win + " btphone " +
                        (app.top() == PageId::Bt ? (app.bt_page().phone_up() ? "on" : "off") : "-");
    Rect mr = app.menu_rect();
    state += mr.empty() ? std::string(" rect -\n")
                        : " rect " + std::to_string(mr.x0) + " " + std::to_string(mr.y0) + " " +
                              std::to_string(mr.x1) + " " + std::to_string(mr.y1) + "\n";
    return state;
}

}
