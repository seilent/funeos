#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "../core/fx.h"
#include "../lib/remote.h"
#include "../svc/events.h"
#include "../svc/page.h"
#include "tokens.h"

namespace fd {

constexpr size_t kSvcHistoryIds = (size_t)(tok::history_rows >> kFxBits);

struct SvcPivotView {
    std::string node, label;
    bool local = false;
    bool operator==(const SvcPivotView& o) const { return node == o.node && label == o.label && local == o.local; }
};

struct SvcSettingView {
    std::string key, label;
    std::vector<std::string> choices;
    int value = 0;
    bool operator==(const SvcSettingView& o) const
    {
        return key == o.key && label == o.label && choices == o.choices && value == o.value;
    }
};

struct SvcView {
    std::string id, name, account;
    int signed_in = -1;
    bool needs_card = false, phone = false, favorites = false, download = false, removing = false, online = false,
         logging_out = false, prefs_bad = false, counted = false, stopped = false, can_login = false;
    uint32_t downloads = 0, queued = 0;
    std::vector<SvcPivotView> pivots;
    std::vector<SvcSettingView> settings;
    SvcLogin login;
    bool operator==(const SvcView& o) const
    {
        return id == o.id && name == o.name && account == o.account && signed_in == o.signed_in &&
               needs_card == o.needs_card && phone == o.phone && favorites == o.favorites && download == o.download &&
               removing == o.removing && online == o.online && logging_out == o.logging_out &&
               prefs_bad == o.prefs_bad && counted == o.counted && stopped == o.stopped && can_login == o.can_login &&
               downloads == o.downloads && queued == o.queued && pivots == o.pivots && settings == o.settings &&
               login == o.login;
    }
    bool operator!=(const SvcView& o) const { return !(*this == o); }
};

struct SvcAppView {
    std::string id, name, state, account, icon;
    uint8_t kind = 0;
    bool home = false, screen_hold = false, removing = false, app = false, update_pending = false, prefs_bad = false,
         can_login = false;
    std::vector<uint8_t> keys;
    int signed_in = -1;
    uint32_t order = 0;
    uint64_t done = 0, total = 0;
    bool operator==(const SvcAppView& o) const
    {
        return id == o.id && name == o.name && state == o.state && account == o.account && kind == o.kind &&
               home == o.home && screen_hold == o.screen_hold && keys == o.keys && signed_in == o.signed_in &&
               icon == o.icon && removing == o.removing && order == o.order && done == o.done && total == o.total &&
               app == o.app && update_pending == o.update_pending && prefs_bad == o.prefs_bad &&
               can_login == o.can_login;
    }
    bool operator!=(const SvcAppView& o) const { return !(*this == o); }
};

class SvcSend {
public:
    virtual ~SvcSend() {}
    virtual uint32_t page_get(const std::string& id, const std::string& node, uint32_t offset, uint16_t count,
                              bool local) = 0;
    virtual uint32_t search(const std::string& id, const std::string& query, uint32_t offset, uint16_t count) = 0;
    virtual void login_start(const std::string& id) = 0;
    virtual void login_phone(const std::string& id) = 0;
    virtual void login_cancel(const std::string& id) = 0;
    virtual SvcLogout logout(const std::string& id) = 0;
    virtual void set_pref(const std::string& id, const std::string& key, const std::string& value) = 0;
    virtual uint32_t favorite_get(const std::string& id, uint64_t key) = 0;
    virtual uint32_t favorite_set(const std::string& id, uint64_t key, bool on) = 0;
    virtual void play_event(const std::string&, const SvcEvent&, bool) {}
    virtual void lyrics_get(const std::string&, uint64_t) {}
    virtual uint32_t action(const std::string&, const std::string&, uint64_t, uint8_t) { return 0; }
    virtual void pages_gone(const std::string&) {}
};

class SvcHistory {
public:
    virtual ~SvcHistory() {}
    virtual const TrackView* view(uint64_t id) const = 0;
    virtual uint32_t history_rev() const = 0;
};

struct SvcRecent {
    std::function<const TrackView*(uint64_t id)> view;
    uint64_t rev = 0;
};

class SvcArt {
public:
    virtual ~SvcArt() {}
    virtual SvcArtState cover(const std::string& id, const std::string& ref, SvcArtPrio prio, uint64_t frame,
                              SvcArtFile& out, bool large = false) = 0;
    virtual SvcArtState peek(const std::string&, const std::string&, SvcArtFile&, bool = false) const
    {
        return SvcArtState::Missed;
    }
    virtual void unwant(const std::string&, const std::string&) {}
    virtual bool artist(const std::string& id, const std::string& ref, const std::string& name) = 0;
    virtual void bad(const std::string& id, const std::string& ref) = 0;
    virtual void good(const std::string& id, const std::string& ref) = 0;
    virtual void shown(uint64_t frame) = 0;
};

}
