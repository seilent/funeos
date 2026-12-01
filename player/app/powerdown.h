#pragma once
#include <cstdint>

#include "../gfx/canvas.h"
#include "../gfx/present.h"

namespace fd {

class App;
class Markers;

class PowerScreen {
public:
    virtual ~PowerScreen() = default;
    virtual Surface target() = 0;
    virtual void present(Rect r) = 0;
    virtual void flush() = 0;
    virtual void begin_frame() = 0;
    virtual uint32_t seq() const = 0;
};

class PowerPanel {
public:
    virtual ~PowerPanel() = default;
    virtual void light_on() = 0;
    virtual void light_off() = 0;
    virtual void sleep(bool on) = 0;
    virtual void stop() = 0;
};

class PresenterScreen : public PowerScreen {
public:
    explicit PresenterScreen(Presenter& p) : p_(p) {}
    Surface target() override;
    void present(Rect r) override;
    void flush() override;
    void begin_frame() override;
    uint32_t seq() const override;

private:
    Presenter& p_;
};

class PowerDown {
public:
    PowerDown(Markers& mk, PowerScreen& s, PowerPanel& pn) : mk_(mk), s_(s), pn_(pn) {}

    void enter(App& app, bool recovery, int64_t now, bool& lit, int64_t& light_at);
    void done();
    bool exit(bool powered_off, bool lit, int64_t light_at);

private:
    Markers& mk_;
    PowerScreen& s_;
    PowerPanel& pn_;
    bool done_ = false;
    uint32_t seq_ = 0;
};

}
