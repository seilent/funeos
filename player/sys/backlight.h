#pragma once
#include <string>

namespace fd {

int backlight_raw(int percent, int max);

class Backlight {
public:
    void open(const std::string& path);
    void percent(int pct);
    void on();
    void off();
    int max() const { return max_; }
    int level() const { return level_; }
    bool lit() const { return lit_; }

private:
    void write(int v) const;

    std::string path_;
    int max_ = 0, top_ = 0, level_ = 0;
    bool lit_ = false;
};

}
