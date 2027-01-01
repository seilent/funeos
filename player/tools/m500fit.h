#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fd {

enum class Fit : uint8_t { Yes, No, Fault };

struct FitFile {
    std::string name, data;
};

struct FitResult {
    Fit fit = Fit::Fault;
    std::string why;
    std::vector<std::string> notes;
    size_t mods = 0, sums = 0, own = 0;
};

FitResult vendor_fits(const uint8_t* img, size_t size, const std::string& kernel, const std::vector<FitFile>& own);

}
