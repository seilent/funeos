#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "../lib/tagfind.h"

namespace fd {

constexpr int kLinkWait = -1;
constexpr size_t kLinkScrobTokenMax = 128;

struct LinkSvcLogin {
    std::string service, uri, host, code, authorize, redirect_prefix, reason;
    bool open = false, phone = false, redirected = false;
    uint8_t result = 0;
    uint32_t seq = 0;
    int64_t expires_at = 0;
};

struct LinkSvcInfo {
    std::string id, name;
    std::vector<std::string> secrets;
    bool pkce = false;
    std::string account;
    int signed_in = -1;
    bool counted = false;
    uint32_t downloads = 0;
};

struct LinkAppStage {
    bool opening = false, open = false, ending = false, asked = false;
    uint32_t have = 0, room = 0, stage = 0;
    int abort = -1;
    uint8_t code = 0;
    std::string text;
};

struct LinkAppState {
    std::string id, text;
    uint32_t version = 0;
    uint8_t state = 0;
    uint32_t stage = 0;
};

enum class LinkLogin : uint8_t { None, Starting, Pending, Done, Failed, Cancelled };

enum class LinkLogoutEnd : uint8_t { Wait, Ok, Failed, Dropped, Cleared };

struct LinkSvcFacts {
    bool id_ok = false, view = false, on = false, up = false, busy = false, stopped = false, refused = false;
    bool can_login = false;
    bool pkce = false, needs_card = false, card = false, gated = false, removing = false, logging_out = false;
    bool other_run = false, other_login = false, counted = false, login_phone = false;
    int signed_in = -1;
    uint32_t downloads = 0, seq = 0, logout_gen = 0;
    std::string account, reason, logout_why, off;
    LinkLogin login = LinkLogin::None;
    LinkLogoutEnd logout_end = LinkLogoutEnd::Wait;
};

class LinkSvc {
public:
    virtual ~LinkSvc() {}
    virtual uint8_t keys(uint32_t session, const std::string& id, std::vector<std::pair<std::string, std::string>>&& kv,
                         int64_t until) = 0;
    virtual int keys_result(const std::string& id, std::string& text) = 0;
    virtual void keys_drop(const std::string& id) = 0;
    virtual uint32_t login_rev() const = 0;
    virtual std::vector<LinkSvcLogin> logins() const = 0;
    virtual bool login_redirect(const std::string& id, uint32_t seq, const std::string& url) = 0;
    virtual void login_cancel(const std::string& id, uint32_t seq) = 0;
    virtual std::vector<LinkSvcInfo> services() const = 0;
    virtual LinkSvcFacts facts(const std::string& id) const = 0;
    virtual void login_phone(const std::string& id, bool start, bool pkce) = 0;
    virtual uint8_t logout(const std::string& id, std::string& text, uint32_t& gen) = 0;
    virtual int app_begin(const std::string& id, uint32_t version, uint32_t size, const std::string& sha,
                          uint32_t& offset, std::string& text) = 0;
    virtual int app_data(uint32_t offset, const std::string& data) = 0;
    virtual uint8_t app_end(const std::string& sha, std::string& text) = 0;
    virtual void app_close() = 0;
    virtual LinkAppStage app_stage() const = 0;
    virtual std::vector<LinkAppState> app_states() = 0;
};

struct LinkScrobLogin {
    uint8_t service = 0;
    std::string user, secret, key, api_secret;
};

class LinkScrob {
public:
    virtual ~LinkScrob() {}
    virtual int auth(const std::string& device, uint32_t rev, bool confirm, uint8_t enabled,
                     std::vector<LinkScrobLogin>& logins) = 0;
    virtual int auth_result() = 0;
    virtual uint32_t auth_rev() const = 0;
    virtual uint8_t refused() const = 0;
    virtual uint8_t sent_to(uint64_t log, uint32_t seq) const = 0;
    virtual bool uncertain(uint64_t log, uint32_t seq) const = 0;
    virtual void served(uint64_t log, uint32_t up_to) = 0;
    virtual void phone_ack(const std::string& key, uint32_t up_to) = 0;
};

struct LinkScrobRow {
    uint8_t row = 0;
    std::string user;
};

struct LinkScrobState {
    LinkScrobRow svc[2];
    bool pair = false, online = false;
    uint8_t sign = 0;
    uint32_t token_gen = 0;
    int64_t expires_at = 0;
};

class LinkScrobSign {
public:
    virtual ~LinkScrobSign() {}
    virtual uint32_t web_seq() const = 0;
    virtual LinkScrobState web_state() const = 0;
    virtual bool web_link(std::string& key, std::string& token) const = 0;
    virtual uint8_t web_lastfm(bool start) = 0;
    virtual int web_lb(std::string& token) = 0;
    virtual int web_lb_result(std::string& user) = 0;
    virtual uint8_t web_out(int service) = 0;
};

using TagHitsFn = std::function<void(TagFound, std::vector<TagHit>)>;
using TagSongsFn = std::function<void(TagFound, std::vector<TagSong>)>;

class LinkTagFind {
public:
    virtual ~LinkTagFind() {}
    virtual uint64_t search(const TagQuery& q, TagHitsFn done) = 0;
    virtual uint64_t songs(const std::string& key, TagSongsFn done) = 0;
    virtual void cancel(uint64_t id) = 0;
};

}
