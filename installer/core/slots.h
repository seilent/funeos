#pragma once
#include <string>

namespace fd::inst {

int slot_index(const std::string& text);
std::string slot_letter(int index);
std::string slot_suffix(int index);
std::string slot_part(const std::string& part, int index);

class Orientation {
public:
    static Orientation stock_on(const std::string& slot);
    static Orientation funeos_on(const std::string& slot);
    static Orientation parse(const std::string& text);
    bool valid() const { return f_ >= 0; }
    int f() const { return f_; }
    int s() const { return f_ < 0 ? -1 : 1 - f_; }
    std::string f_slot() const { return slot_letter(f()); }
    std::string s_slot() const { return slot_letter(s()); }
    std::string f_part(const std::string& part) const { return slot_part(part, f()); }
    std::string s_part(const std::string& part) const { return slot_part(part, s()); }
    std::string text() const;
    bool operator==(const Orientation& o) const { return f_ == o.f_; }
    bool operator!=(const Orientation& o) const { return f_ != o.f_; }

private:
    int f_ = -1;
};

}
