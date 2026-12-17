#pragma once
#include <cstdint>

#include "../board/kinds.h"

namespace fd::style {

enum class UiStyle : uint8_t { Base, Rail, Flood, Strip, StripBlack };

using ColorScheme = board::ColorScheme;

struct Roles {
    uint32_t dark, light, text2, line, key, rail, card, toast, accent, on_accent, on_key, fill;
    int fill_a;
};

}
