#pragma once
#include <cstdint>
#include <string>

#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "backend.h"
#include "hud.h"

namespace fd {

struct MenuLook {
    enum class Kind : uint8_t { None, Sheet, Dialog };
    const char* frame = "";
    uint32_t ground = 0;
    int over = 0;
    Kind kind = Kind::None;
    uint32_t scrim_rgb = 0;
    int scrim_a = 0;
    Rect panel_src;
    Xform panel_xf;
    int panel_a = 256;
    bool rest = false;
};

class MenuFrame {
public:
    MenuFrame(Fonts& f, Toast& t) : fonts_(f), toast_(t) { src_.frame = this; }
    MenuFrame(const MenuFrame&) = delete;
    MenuFrame& operator=(const MenuFrame&) = delete;
    void take_page() { take(page_, page_log_, page_ver_); }
    void take_panel() { take(layer_, panel_log_, panel_ver_); }
    void toast_step(int64_t now);
    void ops(Frame& f, const MenuLook& l);
    const FrameSources& sources() const { return src_; }
    const DamageLog& page_log() const { return page_log_; }
    const DamageLog& panel_log() const { return panel_log_; }

    Buffer scratch;
    Rect bounds;

private:
    void take(Buffer& dst, DamageLog& log, uint32_t& ver);
    struct Src : FrameSources {
        MenuFrame* frame = nullptr;
        bool layer(uint16_t id, LayerRef& r) const override;
        bool extent(uint16_t id, PaintedExt& e) const override;
        bool damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const override;
        Painted content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const override;
    };

    Buffer page_, layer_;
    DamageLog page_log_, panel_log_;
    uint32_t page_ver_ = 0, panel_ver_ = 0;
    Fonts& fonts_;
    Toast& toast_;
    bool toast_on_ = false;
    uint32_t toast_ver_ = 0, toast_gen_ = 0;
    Toast::Look toast_look_;
    std::string toast_text_;
    int toast_h_ = -1;
    Src src_;
};

}
