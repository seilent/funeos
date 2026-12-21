#include "hostpresent.h"

#include <cstdlib>
#include <cstring>

namespace fd {

bool HostPresenter::use_wayland(bool screen)
{
#if FD_DEVCTL
    const char* d = getenv("FUNEOS_DISPLAY");
    return screen && !(d && strcmp(d, "drm") == 0);
#else
    return screen;
#endif
}

bool HostPresenter::open(const std::string& spec, bool screen)
{
    wl_on_ = use_wayland(screen);
    if (!wl_on_)
        return drm_.open(spec, screen);
    wl_.set_app_id(kAppId);
    wl_.set_title("funeOS");
    wl_.set_output(board::kOutputW, board::kOutputH);
    return wl_.open(spec, true);
}

std::string HostPresenter::describe() const
{
    if (!wl_on_)
        return drm_.describe();
    PresentMode m = wl_.mode();
    return std::string(m == PresentMode::Direct ? "direct" : m == PresentMode::Copy ? "copy" : "warp") + " wayland";
}

HostPresenter::S HostPresenter::shown(uint32_t* seq) const
{
    if (!wl_on_)
        return drm_.shown(seq);
    *seq = wl_.commits();
    return {};
}

bool HostPresenter::take_touch(std::vector<WlTouch>& out)
{
    if (wl_on_)
        return wl_.take_touch(out);
    out.clear();
    return false;
}

}
