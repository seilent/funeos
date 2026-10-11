#pragma once
#include <string>
#include <vector>

#include "../core/fx.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/glyph.h"
#include "list.h"

namespace fd {

bool draw_clipped(Canvas& c, Fonts& f, const TextStyle& st, const std::string& s, int x64, int base, int a, Rect clip);

class Chrome {
public:
    void measure(Fonts& f, const char* word, std::vector<const char*> pivots);
    int pivots() const { return (int)names_.size(); }
    int active() const { return active_; }
    void set_active(int i) { active_ = i; }
    int header_w64() const { return header_w64_; }
    int pivot_x64(int i) const;
    bool draw(Canvas& c, Fonts& f, fx fly) const;
    int pivot_hit(fx x, fx y) const;
    bool header_hit(fx x, fx y) const;

private:
    const char* word_ = "";
    std::vector<const char*> names_;
    std::vector<int> w64_[2];
    int header_w64_ = 0;
    int active_ = 0;
};

bool draw_list_row(Canvas& c, Fonts& f, GlyphCache* g, const Row& r, int top, fx primary_alpha);
void draw_focus_bar(Canvas& c, int y, fx pitch);
bool touch_tap(fx x0, fx y0, fx x1, fx y1);

enum class PlayState { None, Playing, Paused };
Rect status_rect();
void draw_status(Canvas& c, GlyphCache& g, int battery, PlayState st, int a256);

}
