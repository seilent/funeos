#include "lyroff.h"

#include <algorithm>

namespace fd {

bool lyr_offset_parse(const std::string& s, int32_t& ms)
{
    size_t i = !s.empty() && s[0] == '-';
    if (i == s.size() || s.size() - i > 5)
        return false;
    int32_t v = 0;
    for (; i < s.size(); i++) {
        if (s[i] < '0' || s[i] > '9')
            return false;
        v = v * 10 + (s[i] - '0');
    }
    if (v > kLyrOffsetMax)
        return false;
    ms = s[0] == '-' ? -v : v;
    return true;
}

void LyricsOffsetField::open(uint64_t id, int32_t ms)
{
    id_ = id;
    value_ = start_ = ms;
    editing_ = false;
}

void LyricsOffsetField::begin()
{
    start_ = value_;
    editing_ = true;
}

int32_t LyricsOffsetField::step(int d, bool coarse)
{
    return set(value_ + d * (coarse ? kLyrOffsetCoarse : kLyrOffsetStep));
}

int32_t LyricsOffsetField::set(int32_t ms)
{
    if (editing_)
        value_ = std::clamp(ms, -kLyrOffsetMax, kLyrOffsetMax);
    return value_;
}

void LyricsOffsetField::commit()
{
    start_ = value_;
    editing_ = false;
}

int32_t LyricsOffsetField::drop()
{
    value_ = start_;
    editing_ = false;
    return start_;
}

void LyricsOffsetField::set_external(int32_t ms)
{
    value_ = start_ = ms;
    editing_ = false;
}

std::string LyricsOffsetField::text() const
{
    std::string s = std::to_string(value_ < 0 ? -(int64_t)value_ : (int64_t)value_) + " MS";
    return value_ > 0 ? s + " AHEAD" : value_ < 0 ? s + " BEHIND" : s;
}

std::string LyricsOffsetField::entry() const { return std::to_string(value_); }

}
