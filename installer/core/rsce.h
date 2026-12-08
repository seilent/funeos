#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fd::inst {

constexpr uint64_t kRsceBlock = 512;
constexpr size_t kBmpHead = 54;

struct RsceEntry {
    std::string name;
    uint64_t at = 0, size = 0;
};

struct Rsce {
    uint64_t head = 0;
    std::vector<RsceEntry> entries;
    size_t logo = 0, kernel = 0;
    bool logos = false;
};

struct RsceSpan {
    uint64_t sector = 0, count = 0;
};

std::string rsce_head(const uint8_t* d, size_t have, uint64_t span, uint64_t& head);
std::string rsce_read(const uint8_t* d, size_t have, uint64_t span, Rsce& out);
std::string rsce_logos(Rsce& r);
std::string rsce_fit(const Rsce& r, const uint8_t* at_logo, const uint8_t* at_kernel, const uint8_t* logo,
                     uint64_t logo_n, const uint8_t* kernel, uint64_t kernel_n);
std::string rsce_swap(const std::vector<uint8_t>& from, const Rsce& r, const uint8_t* logo, uint64_t logo_n,
                      const uint8_t* kernel, uint64_t kernel_n, std::vector<uint8_t>& out);
bool rsce_outside(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, const Rsce& r);
RsceSpan rsce_span(const RsceEntry& e);

}
