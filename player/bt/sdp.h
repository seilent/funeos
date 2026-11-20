#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace fd {

struct SdpDe {
    uint8_t type = 0;
    uint64_t u = 0;
    std::string text;
    std::vector<SdpDe> seq;
};

bool sdp_parse(const uint8_t*& p, const uint8_t* end, SdpDe& out);
std::map<uint16_t, SdpDe> sdp_attrs(const SdpDe& rec);
uint16_t sdp_obex_psm(const std::map<uint16_t, SdpDe>& a);
bool sdp_is_tg(const std::map<uint16_t, SdpDe>& a);
bool sdp_tg_query(int fd, int timeout_ms, std::vector<uint8_t>& lists, std::string& why, int stop = -1);
uint16_t sdp_lists_psm(const std::vector<uint8_t>& lists);
uint16_t bt_sdp_obex_psm(const std::string& address, int timeout_ms, std::string& why, int stop = -1);

}
