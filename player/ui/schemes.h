#pragma once
#include <cstdint>

#include "../board/kinds.h"

namespace fd::style {

enum class UiStyle : uint8_t { Base, Rail, Flood, Strip };

using ColorScheme = board::ColorScheme;

struct Roles {
    uint32_t dark, light, text2, line, track, key, rail, card, toast, accent, on_accent, on_key, toast_sub, fill,
        seek_fill;
    int fill_a;
};

}
