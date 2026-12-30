#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "../core/input.h"
#include "../core/tween.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/present.h"
#include "backend.h"
#include "hud.h"
#include "menuframe.h"
#include "overlay.h"
#include "rows.h"

namespace fd {

class SetupPage {
public:
    enum class Act : uint8_t { None, Start, PowerOff, Fastboot, Format, Android };

    explicit SetupPage(Fonts& f) : fonts_(f), mf_(f, toast_) {}
    SetupPage(const SetupPage&) = delete;
    SetupPage& operator=(const SetupPage&) = delete;
    void choose(std::vector<std::string> values, std::vector<std::string> items, int pick);
    void working(const std::string& line);
    void count(int64_t now);
    void error(const std::string& why, int64_t now);
    void choice(const std::string& why, int64_t now);
    void open_sheet(int64_t now);
    void open_confirm(int64_t now);
    void toast(const std::string& line, const std::string& sub, int64_t now);
    void failed(const std::string& line, const std::string& sub, int64_t now);
    Act event(const Event& e, int64_t now);
    int pick() const { return pick_; }
    bool confirm_open() const { return over_ != Over::None && !closing_; }
    std::string dialog() const { return confirm_open() ? title_ : ""; }
    Shown frame(int64_t now, Frame& f, Backend& b, Presenter& p, FrameHooks& h, uint64_t seq = 0);
    bool animating(int64_t now) const;
    int64_t wake_at(int64_t now) const;

private:
    enum class Form : uint8_t { Choose, Working, Blank };
    enum class Over : uint8_t { None, Sheet, Confirm, Error, Choice, Erase, Android };

    void open(Over o, const std::string& title, std::vector<std::string> items, int focus, int lead, int64_t now);
    void close(int64_t now);
    void open_next(int64_t now);
    bool moving(int64_t now) const;
    int duration() const;
    Act accept(int item, int64_t now);
    Act activate(int row, int64_t now);
    void move_row(int to, int64_t now);
    bool rows() const { return form_ == Form::Choose; }
    int row_hit(fx x, fx y) const;
    int row_top(int i) const;
    void lay();
    void draw_page(Canvas& c, int64_t now);
    void ops(int64_t now, Frame& f);

    Fonts& fonts_;
    Form form_ = Form::Blank;
    Over over_ = Over::None, next_ = Over::None;
    bool closing_ = false, down_ = false, dirty_ = true;
    int64_t over_at_ = 0;
    fx down_x_ = 0, down_y_ = 0;
    std::string line_, title_, word_;
    int64_t since_ = -1, secs_ = 0;
    std::vector<std::string> values_, items_, menu_items_;
    int pick_ = 0, focus_ = 0, prev_focus_ = -1, lead_ = 0;
    Tween mix_;
    Menu menu_;
    Toast toast_;
    MenuFrame mf_;
    std::string why_;
    std::vector<fx> tops_ = {0};
    std::vector<int> heights_;
    std::vector<SettingsLines> row_lines_;
    TextBlock line_b_;
    fx extra_ = 0;
    bool page_dirty_ = true, panel_dirty_ = true, faded_ = false, laid_ready_ = false;
};

}
