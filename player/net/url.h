#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace fd {

struct Url {
    std::string scheme, host, target;
    int port = 0;
    bool tls() const { return scheme == "https"; }
    std::string authority() const;
    std::string text() const;
};

bool url_parse(const std::string& s, Url& u);
bool url_resolve(const Url& base, const std::string& ref, Url& out);
bool url_in(const Url& u, const std::vector<std::string>& hosts);
bool ipv4_parse(const std::string& s, uint32_t& addr);
std::string ipv4_text(uint32_t addr);

}
