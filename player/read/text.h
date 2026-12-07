#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "caps.h"

namespace fd {

constexpr uint32_t kBadCode = 0xFFFD;

struct Utf8Step {
    uint32_t cp = 0;
    uint8_t need = 0, lo = 0x80, hi = 0xBF;

    int put(uint8_t b, uint32_t* out);
    bool flush(uint32_t* out);
};

uint32_t utf8_take(const uint8_t*& p, const uint8_t* end);
uint32_t utf8_emit(uint32_t c, char* out);
bool utf8_strict(const char* s, size_t n);

struct Shown {
    char b[kShownMax];
    uint32_t n = 0;
    uint32_t cap = kShownMax;
    bool space = false, full = false;

    void add(std::string_view s);
    std::string_view view() const { return std::string_view(b, n); }
};

size_t shown_cut(const char* s, size_t n, char* out, size_t cap);

inline bool ascii_space(uint8_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
inline uint8_t ascii_lower(uint8_t c) { return c >= 'A' && c <= 'Z' ? (uint8_t)(c + 32) : c; }
bool ascii_ieq(std::string_view a, std::string_view b);
bool ascii_has(std::string_view hay, std::string_view needle);
bool word_in(std::string_view list, std::string_view word);
std::string_view trim_space(std::string_view s);
uint32_t type_key(std::string_view name);
uint32_t class_key(std::string_view name);

}
