#include "switchset.h"

#include <algorithm>

namespace fd {

namespace {

constexpr int kLowScreenOffS = 10, kLowBrightness = 20, kLowCpuStep = 2;

}

SwitchPlan switch_plan(bool held, const Prefs& base)
{
    SwitchPlan pl;
    if (!board::kHasHold || !held)
        return pl;
    Prefs v = base;
    if (base.hold_set & kHoldAirplane) {
        v.wifi_radio = v.bt_radio = false;
        pl.ov.put(PKey::WifiRadio, v);
        pl.ov.put(PKey::BtRadio, v);
    }
    if (base.hold_set & kHoldLowPower) {
        v.screen_off_s = base.screen_off_s > 0 ? std::min(base.screen_off_s, kLowScreenOffS) : kLowScreenOffS;
        v.brightness = std::min(base.brightness, kLowBrightness);
        v.saver_mode = SaverMode::Off;
        v.fetch_lyrics = v.fetch_art = false;
        for (PKey k : {PKey::ScreenOff, PKey::Brightness, PKey::SaverMode, PKey::FetchLyrics, PKey::FetchArt})
            pl.ov.put(k, v);
        pl.cpu = kLowCpuStep;
    }
    return pl;
}

}
