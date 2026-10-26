#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "../core/input.h"
#include "../core/tween.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/present.h"
#include "../sys/boottarget.h"
#include "hud.h"
#include "overlay.h"

namespace fd {

class RecoveryPage {
public:
    enum class Act : uint8_t { None, Funeos, Android, Fastboot, PowerOff };
    static constexpr int kRows = 4;

    explicit RecoveryPage(Fonts& f) : fonts_(f) {}
    void menu(const std::string& line, int confirm_row = 1);
    void working(const std::string& line);
    void status_page(const std::string& title, const std::string& line,
                     const std::vector<std::pair<std::string, std::string>>& rows);
    void open_confirm(int64_t now);
    void toast(const std::string& line, const std::string& sub, int64_t now);
    Act event(const Event& e, int64_t now);
    int focus() const { return focus_; }
    bool confirm_open() const { return over_ && !closing_; }
    void frame(int64_t now, Presenter& p);
    bool animating(int64_t now) const;
    int64_t wake_at(int64_t now) const;

private:
    enum class Form : uint8_t { Menu, Working };

    void close(int64_t now);
    bool moving(int64_t now) const;
    int duration() const;
    Act activate(int row, int64_t now);
    void move_row(int to, int64_t now);
    int row_hit(fx x, fx y) const;
    void draw_page(Canvas& c, int64_t now, bool hide_focus);

    Fonts& fonts_;
    Form form_ = Form::Menu;
    bool over_ = false, closing_ = false, down_ = false, dirty_ = true;
    int64_t over_at_ = 0;
    fx down_x_ = 0, down_y_ = 0;
    std::string line_, title_ = "recovery";
    std::vector<std::pair<std::string, std::string>> info_;
    std::vector<std::string> items_;
    int focus_ = 0, prev_focus_ = -1, confirm_row_ = 1;
    Tween bar_y_, mix_;
    Menu menu_;
    Toast toast_;
    Buffer page_, layer_;
    Rect bounds_;
};

class RecoveryRun {
public:
    RecoveryRun(RecoveryPage& page, std::function<std::string(BootTarget)> write, std::string run_dir)
        : page_(page), write_(std::move(write)), run_(std::move(run_dir))
    {
    }
    void act(RecoveryPage::Act a, int64_t now);
    bool finish(int64_t now);
    bool busy() const { return done_ != nullptr; }

private:
    RecoveryPage& page_;
    std::function<std::string(BootTarget)> write_;
    std::string run_;
    const char* done_ = nullptr;
};

}
