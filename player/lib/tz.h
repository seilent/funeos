#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace fd::tz {

struct Local {
    int64_t utc;
    int32_t off;
};

struct Place {
    std::string id;
    int64_t at = 0;
};

int zone_of(std::string_view id);
int32_t offset_at(int zone, int64_t utc);
int64_t next_change(int zone, int64_t utc);
Local from_local(int zone, int64_t local);
std::vector<uint8_t> place_meta(const Place& p);
Place meta_place(const std::vector<uint8_t>& m);

}
