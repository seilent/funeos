#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "../core/input.h"
#include "../core/tween.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/present.h"
#include "hud.h"
#include "menuframe.h"
#include "overlay.h"
#include "rows.h"

namespace fd {

class RecoveryPage {
public:
    enum class Act : uint8_t {
        None,
        Funeos,
        Android,
        Fastboot,
        PowerOff,
        Blockie,
        Wipe,
        Install,
        Skip,
        Row,
        Pick,
        Back,
        BuiltIn,
        Logs,
        Safe,
        Settings,
        Data,
    };
    struct Row {
        const char* id;
        std::string title;
        Act act;
        std::vector<std::string> asks;
        std::string value;
        std::vector<std::string> words;
        std::string body, sub;
    };

    explicit RecoveryPage(Fonts& f) : fonts_(f), mf_(f, toast_) { b_.shows_own(true); }
    RecoveryPage(const RecoveryPage&) = delete;
    RecoveryPage& operator=(const RecoveryPage&) = delete;
    void menu(const std::string& line, const std::string& confirm, bool player, bool own, const std::string& focus,
              int part = -1);
    int part() const { return part_; }
    void menu(const std::string& line, const std::vector<Row>& rows, int focus);
    void set_row(int row, const std::string& value, std::vector<std::string> asks);
    void redraw()
    {
        dirty_ = true;
        b_.full_redraw();
    }
    std::string toast_text() const { return toast_.artist() + " / " + toast_.title(); }
    bool toast_visible(int64_t now) const { return toast_.visible(now); }
    void menu(const std::string& title, const std::string& line, const std::vector<Row>& rows, int focus);
    void open_values(const std::string& title, const std::vector<std::string>& items, int mark, bool wrap, int64_t now);
    void open_list(const std::string& title, const std::vector<std::string>& items, int focus, int64_t now);
    int picked() const { return picked_; }
    bool sheet_open() const { return over_ && !closing_ && over_kind_ == Over::Values; }
    bool list_open() const { return (over_ && !closing_ && over_kind_ == Over::List) || list_next_; }
    bool list_waiting() const { return list_next_; }
    void dismiss(int64_t now) { close(now); }
    void working(const std::string& line);
    void status_page(const std::string& title, const std::string& line,
                     const std::vector<std::pair<std::string, std::string>>& rows);
    void ask(int row, int64_t now);
    void toast(const std::string& line, const std::string& sub, int64_t now);
    Act event(const Event& e, int64_t now);
    Act tap_row(int row, int64_t now);
    Act answer(bool yes, int64_t now);
    int focus() const { return focus_; }
    bool confirm_open() const { return over_ && !closing_; }
    bool confirming() const { return (over_ && !closing_) || ask_next_; }
    bool settled(int64_t now) const { return !moving(now) && !(over_ && closing_); }
    bool hits(fx x, fx y) const;
    const std::vector<Row>& rows() const { return rows_; }
    const std::string& title() const { return title_; }
    const std::string& line() const { return line_; }
    void split_line(bool on);
    int row_h(const Row& r) const;
    int line_room(const std::string& line, bool split) const;
    const std::vector<std::pair<std::string, std::string>>& info() const { return info_; }
    const Menu& dialog() const { return menu_; }
    void frame(int64_t now, Presenter& p);
    bool animating(int64_t now) const;
    int64_t wake_at(int64_t now) const;

private:
    enum class Form : uint8_t { Menu, Working };
    enum class Over : uint8_t { Ask, List, Values };

    void close(int64_t now);
    void open_ask(int row, int at, int64_t now);
    Act confirm_yes(int64_t now);
    void settle(int64_t now);
    bool moving(int64_t now) const;
    int duration() const;
    Act activate(int row, int64_t now);
    void move_row(int to, int64_t now);
    int row_hit(fx x, fx y) const;
    int row_top(size_t i) const;
    int lay_line(const std::string& line, bool split, TextBlock* b) const;
    void lay();
    void draw_page(Canvas& c, int64_t now, bool hide_focus);
    void ops(int64_t now, Frame& f);

    Fonts& fonts_;
    Form form_ = Form::Menu;
    bool over_ = false, closing_ = false, down_ = false, dirty_ = true, split_ = false;
    int64_t over_at_ = 0;
    fx down_x_ = 0, down_y_ = 0;
    std::string line_, title_ = "recovery";
    std::vector<std::pair<std::string, std::string>> info_;
    std::vector<std::string> items_;
    std::vector<Row> rows_;
    std::vector<fx> tops_ = {0};
    std::vector<int> heights_;
    std::vector<SettingsLines> row_lines_;
    TextBlock line_b_[2];
    fx extra_ = 0;
    bool laid_ready_ = false;
    int focus_ = 0, prev_focus_ = -1, ask_row_ = 0, ask_at_ = 0, ask_lead_ = 0, picked_ = -1;
    Over over_kind_ = Over::Ask;
    bool list_next_ = false;
    std::string next_title_;
    std::vector<std::string> next_items_;
    int next_focus_ = 0;
    bool ask_next_ = false;
    Tween mix_;
    Menu menu_;
    Toast toast_;
    MenuFrame mf_;
    CpuBackend b_;
    FrameHooks hooks_;
    bool faded_ = false, hidden_ = false;
    int part_ = 0;
};

}
