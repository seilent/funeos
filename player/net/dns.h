#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fd {

constexpr uint16_t kDnsEdns = 1232;
constexpr uint32_t kDnsTtlCapS = 600;

struct DnsAnswer {
    int rcode = 0;
    bool truncated = false;
    std::vector<uint32_t> addrs;
    uint32_t ttl = 0;
    std::string tail;
};

size_t dns_query(uint8_t* out, size_t cap, uint16_t id, const std::string& name);
bool dns_parse(const uint8_t* p, size_t n, uint16_t id, const std::string& name, DnsAnswer& a);
std::vector<uint32_t> resolv_servers(const std::string& text);
bool dns_name_ok(const std::string& name);

}
