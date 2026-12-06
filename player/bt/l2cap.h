#pragma once
#include <cstdint>
#include <string>

namespace fd {

struct L2capInfo {
    int error = 0;
    uint16_t imtu = 0, omtu = 0;
    uint8_t mode = 0;
};

bool bt_bdaddr(const std::string& s, uint8_t out[6]);
bool bt_acl_up(const std::string& address);
bool bt_acl_auth(const std::string& address, bool& listed);
bool bt_acl_encrypted(const std::string& address);
int bt_l2cap_connect(const std::string& address, uint16_t psm, bool ertm, int timeout_ms, L2capInfo& info,
                     int stop = -1);
int bt_l2cap_listen(uint16_t psm, L2capInfo& info);
int bt_l2cap_accept(int fd, std::string& address, L2capInfo& info);

}
