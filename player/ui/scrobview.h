#pragma once
#include <cstdint>
#include <functional>
#include <string>

#include "scrobrow.h"
#include "svcmodel.h"

namespace fd {

constexpr const char* kScrobLfmPage = "lastfm";
constexpr int64_t kScrobLfmCloseMs = 2000;

struct ScrobView {
    ScrobRowView svc[kScrobRowSvcs];
    SvcLogin login;
    bool pair = false, online = false;
    bool operator==(const ScrobView& o) const
    {
        return svc[0] == o.svc[0] && svc[1] == o.svc[1] && login == o.login && pair == o.pair && online == o.online;
    }
    bool operator!=(const ScrobView& o) const { return !(*this == o); }
};

struct ScrobCalls {
    std::function<bool()> start;
    std::function<void()> cancel;
    std::function<bool(int)> sign_out;
};

class ScrobLoginSend : public SvcSend {
public:
    SvcSend* inner = nullptr;
    const ScrobCalls* calls = nullptr;
    uint32_t page_get(const std::string& id, const std::string& node, uint32_t offset, uint16_t count,
                      bool local) override
    {
        return inner ? inner->page_get(id, node, offset, count, local) : 0;
    }
    uint32_t search(const std::string& id, const std::string& query, uint32_t offset, uint16_t count) override
    {
        return inner ? inner->search(id, query, offset, count) : 0;
    }
    void login_start(const std::string& id) override
    {
        if (id != kScrobLfmPage) {
            if (inner)
                inner->login_start(id);
        } else if (calls && calls->start) {
            calls->start();
        }
    }
    void login_phone(const std::string& id) override
    {
        if (id != kScrobLfmPage && inner)
            inner->login_phone(id);
    }
    void login_cancel(const std::string& id) override
    {
        if (id != kScrobLfmPage) {
            if (inner)
                inner->login_cancel(id);
        } else if (calls && calls->cancel) {
            calls->cancel();
        }
    }
    SvcLogout logout(const std::string& id) override { return inner ? inner->logout(id) : SvcLogout::Failed; }
    void set_pref(const std::string& id, const std::string& key, const std::string& value) override
    {
        if (inner)
            inner->set_pref(id, key, value);
    }
    uint32_t favorite_get(const std::string& id, uint64_t key) override
    {
        return inner ? inner->favorite_get(id, key) : 0;
    }
    uint32_t favorite_set(const std::string& id, uint64_t key, bool on) override
    {
        return inner ? inner->favorite_set(id, key, on) : 0;
    }
};

}
