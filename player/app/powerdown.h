#pragma once
#include <cstdint>

#include "../gfx/present.h"

namespace fd {

class App;
class Markers;

class PowerPanel {
public:
    virtual ~PowerPanel() = default;
    virtual void light_on() = 0;
    virtual void light_off() = 0;
    virtual void sleep(bool on) = 0;
    virtual void stop() = 0;
};

class PowerDown {
public:
    PowerDown(Markers& mk, Presenter& p, PowerPanel& pn) : mk_(mk), p_(p), pn_(pn) {}

    void enter(App& app, bool recovery, int64_t now, bool& lit, int64_t& light_at);
    void done();
    bool exit(bool powered_off, bool lit, int64_t light_at, bool stay_dark);

private:
    void frames(App& app);
    uint32_t seq() const;

    Markers& mk_;
    Presenter& p_;
    PowerPanel& pn_;
    bool done_ = false;
    uint32_t seq_ = 0;
};

}
