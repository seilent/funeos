#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fd {

constexpr int kLinkWait = -1;

struct LinkSvcLogin {
    std::string service, uri, host, code, authorize, redirect_prefix;
    bool open = false, phone = false;
    uint8_t result = 0;
    uint32_t seq = 0;
    int64_t expires_at = 0;
};

struct LinkSvcInfo {
    std::string id, name;
    std::vector<std::string> secrets;
    bool pkce = false;
};

class LinkSvc {
public:
    virtual ~LinkSvc() {}
    virtual uint8_t keys(uint32_t session, const std::string& id, std::vector<std::pair<std::string, std::string>>&& kv,
                         int64_t until) = 0;
    virtual int keys_result(const std::string& id) = 0;
    virtual void keys_drop(const std::string& id) = 0;
    virtual uint32_t login_rev() const = 0;
    virtual std::vector<LinkSvcLogin> logins() const = 0;
    virtual bool login_redirect(const std::string& id, uint32_t seq, const std::string& url) = 0;
    virtual void login_cancel(const std::string& id, uint32_t seq) = 0;
    virtual std::vector<LinkSvcInfo> services() const = 0;
};

}
