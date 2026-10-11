#pragma once
#include "../core/fx.h"
#include "../gfx/font.h"
#include "tokens.h"

namespace fd {

struct Role {
    fx size;
    Weight weight;
    Case tcase;
    fx alpha;
    fx tracking;

    TextStyle style() const { return {weight, text_px(size), fx_round(to_px(tracking) * 64), tcase}; }
};

constexpr Weight weight_of(const char* s) { return s[0] == 'L' ? Weight::Light : s[0] == 'B' ? Weight::Bold : Weight::Regular; }
constexpr Case case_of(const char* s) { return s[0] == 'l' ? Case::Lower : s[0] == 'u' ? Case::Upper : Case::Mixed; }

#define FD_ROLE(n, track) \
    Role { tok::type_##n##_size, weight_of(tok::type_##n##_style), case_of(tok::type_##n##_case), tok::type_##n##_alpha, track }

namespace role {
inline constexpr Role hubHeader = FD_ROLE(hubHeader, tok::trackingHeader);
inline constexpr Role homeItem = FD_ROLE(homeItem, tok::tracking);
inline constexpr Role homeSubtitle = FD_ROLE(homeSubtitle, tok::tracking);
inline constexpr Role pivotActive = FD_ROLE(pivotActive, tok::tracking);
inline constexpr Role pivotInactive = FD_ROLE(pivotInactive, tok::tracking);
inline constexpr Role watermark = FD_ROLE(watermark, tok::tracking);
}

#undef FD_ROLE

constexpr uint32_t kWhite = 0xFFFFFF;

}
