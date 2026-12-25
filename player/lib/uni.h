#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>

namespace fd {

template <size_t N> size_t uni_run(const uint32_t (&at)[N], char32_t c)
{
    return (size_t)(std::upper_bound(at, at + N, (uint32_t)c) - at) - 1;
}

std::u32string uni_cps(const std::string& s);
std::string uni_utf8(const std::u32string& s);
std::u32string uni_nfkc(const std::u32string& s);
std::u32string uni_nfc(const std::u32string& s);
char32_t uni_low(char32_t c);
std::string uni_name(const std::string& s);

}
