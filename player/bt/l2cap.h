#pragma once
#include <cstdint>
#include <string>

namespace fd {

struct L2capInfo {
    int error = 0;
    uint16_t imtu = 0, omtu = 0;
    uint8_t mode = 0;
};

struct BtHciEvent {
    enum Type { SniffStatus, ExitStatus, ModeChange, LinkUp, LinkEnd } type = ModeChange;
    uint8_t status = 0, mode = 0, reason = 0;
    uint16_t handle = 0, interval = 0;
    std::string address;
};

bool bt_bdaddr(const std::string& s, uint8_t out[6]);
bool bt_acl_handle(const std::string& address, uint16_t& handle);
int bt_hci_open();
int bt_hci_links();
bool bt_hci_sniff(int fd, uint16_t handle, bool on);
int bt_hci_read(int fd, BtHciEvent& e);
bool bt_acl_up(const std::string& address);
bool bt_acl_auth(const std::string& address, bool& listed);
bool bt_acl_encrypted(const std::string& address);
int bt_l2cap_connect(const std::string& address, uint16_t psm, bool ertm, int timeout_ms, L2capInfo& info,
                     int stop = -1);
int bt_l2cap_listen(uint16_t psm, L2capInfo& info);
int bt_l2cap_accept(int fd, std::string& address, L2capInfo& info);

}
