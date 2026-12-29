#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace fd {

constexpr int kSectionCount = 38;

struct SectionKey {
    int letter = 0;
    std::string sort;
};

SectionKey section_key(std::string_view title, bool ignore_the);
const char* section_letter(int i);

struct SectionRow {
    uint32_t v;
    bool div;
};

struct SectionRows {
    std::vector<SectionRow> rows;
    int first[kSectionCount], last = -1;

    SectionRows() { std::fill(first, first + kSectionCount, -1); }
    void push(int sec, uint32_t v)
    {
        if (sec != last) {
            if (first[sec] < 0)
                first[sec] = (int)rows.size();
            rows.push_back({(uint32_t)sec, true});
            last = sec;
        }
        rows.push_back({v, false});
    }
};

std::string fold_lower(std::string_view s);
uint64_t artist_key(std::string_view name);
std::vector<std::string> link_mbids(const std::string& joined, size_t artists);

}
