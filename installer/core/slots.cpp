#include "slots.h"

namespace fd::inst {

namespace {

constexpr const char* kLetters[2] = {"a", "b"};
constexpr const char* kSuffixes[2] = {"_a", "_b"};

}

int slot_index(const std::string& text)
{
    for (int i = 0; i < 2; i++)
        if (text == kLetters[i] || text == kSuffixes[i])
            return i;
    return -1;
}

std::string slot_letter(int index) { return index == 0 || index == 1 ? kLetters[index] : ""; }

std::string slot_suffix(int index) { return index == 0 || index == 1 ? kSuffixes[index] : ""; }

std::string slot_part(const std::string& part, int index)
{
    return index == 0 || index == 1 ? part + kSuffixes[index] : "";
}

Orientation Orientation::stock_on(const std::string& slot)
{
    Orientation o;
    int i = slot_index(slot);
    o.f_ = i < 0 ? -1 : 1 - i;
    return o;
}

Orientation Orientation::funeos_on(const std::string& slot)
{
    Orientation o;
    o.f_ = slot_index(slot);
    return o;
}

Orientation Orientation::parse(const std::string& text)
{
    for (int i = 0; i < 2; i++) {
        Orientation o;
        o.f_ = i;
        if (text == o.text())
            return o;
    }
    return Orientation();
}

std::string Orientation::text() const { return valid() ? "F=" + f_slot() + " S=" + s_slot() : ""; }

}
