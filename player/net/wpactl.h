#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace fd {

enum class WifiSec : uint8_t { Open, Psk, Unsupported };

struct WpaBss {
    int id = -1, freq = 0, level = 0;
    std::string bssid, ssid, flags;
};

struct WpaNet {
    int id = -1;
    std::string ssid;
    WifiSec sec = WifiSec::Psk;
    bool current = false, disabled = false, temp = false;
};

struct WifiTxtNet {
    std::string ssid, psk;
};

struct WpaEvent {
    enum Type { None, ScanResults, ScanFailed, Connected, Disconnected, TempDisabled, NotFound, Terminating } type = None;
    int id = -1;
    std::string bssid, reason;
};

bool wpa_unescape(const std::string& in, std::string& out);
std::string wpa_kv(const std::string& reply, const char* key);
bool wpa_bss(const std::string& reply, WpaBss& out);
std::vector<WpaNet> wpa_networks(const std::string& reply);
bool wpa_only_24(const std::string& reply);
WpaEvent wpa_event(const std::string& line);
WifiSec wpa_security(const std::string& flags);
bool wpa_hidden(const std::string& ssid);
std::string wpa_ssid_arg(const std::string& ssid);
bool wpa_psk_ok(std::string_view psk);
bool wpa_psk_cmd(const std::string& id, const std::string& ssid, const std::string& psk, std::string& cmd);
std::string wpa_redact(const std::string& cmd);
std::string wpa_hex(const std::string& bytes);
int wpa_conf_networks(const std::string& conf);
std::string wifi_shown(const std::string& ssid);
int wifi_txt(const std::string& text, std::vector<WifiTxtNet>& out);
bool wpa_conf_add(const std::string& conf, const std::vector<WifiTxtNet>& nets, const std::string& run,
                  std::string& out);
int wpa_conf_rekey(const std::string& conf, std::string& out, std::vector<int>& kept);

}
