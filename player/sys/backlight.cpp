#include "backlight.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "../board/board.h"
#include "../lib/util.h"
#include "sd.h"

namespace fd {

int backlight_raw(int percent, int max) { return std::max(1, (std::clamp(percent, 0, 100) * max + 50) / 100); }

void Backlight::open(const std::string& path)
{
    path_ = path;
    size_t slash = path.rfind('/');
    std::string dir = slash == std::string::npos ? "." : path.substr(0, slash);
    std::string s = trim(read_small(dir + "/max_brightness"));
    max_ = s.empty() || s.size() > 6 || s.find_first_not_of("0123456789") != std::string::npos ? 0 : atoi(s.c_str());
    if (max_ <= 0)
        max_ = board::kBacklightMax;
    top_ = max_ == board::kBacklightMax ? board::kBacklightTop : max_;
}

void Backlight::percent(int pct)
{
    int v = backlight_raw(pct, top_);
    if (v == level_)
        return;
    level_ = v;
    if (lit_)
        write(v);
}

void Backlight::on()
{
    lit_ = true;
    write(level_);
}

void Backlight::off()
{
    lit_ = false;
    write(0);
}

void Backlight::write(int v) const
{
    FILE* f = fopen(path_.c_str(), "w");
    if (!f)
        return;
    fprintf(f, "%d\n", v);
    fclose(f);
}

}
