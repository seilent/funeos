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
    bool operator==(const SvcPivotView& o) const { return node == o.node && label == o.label; }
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
    bool needs_card = false, phone = false, favorites = false;
    std::vector<SvcPivotView> pivots;
    std::vector<SvcSettingView> settings;
    SvcLogin login;
    bool operator==(const SvcView& o) const
    {
        return id == o.id && name == o.name && account == o.account && signed_in == o.signed_in &&
               needs_card == o.needs_card && phone == o.phone && favorites == o.favorites && pivots == o.pivots &&
               settings == o.settings && login == o.login;
    }
    bool operator!=(const SvcView& o) const { return !(*this == o); }
};

class SvcSend {
public:
    virtual ~SvcSend() {}
    virtual uint32_t page_get(const std::string& id, const std::string& node, uint32_t offset, uint16_t count) = 0;
    virtual uint32_t search(const std::string& id, const std::string& query, uint32_t offset, uint16_t count) = 0;
    virtual void login_start(const std::string& id) = 0;
    virtual void login_phone(const std::string& id) = 0;
    virtual void login_cancel(const std::string& id) = 0;
    virtual void logout(const std::string& id) = 0;
    virtual void set_pref(const std::string& id, const std::string& key, const std::string& value) = 0;
    virtual uint32_t favorite_get(const std::string& id, uint64_t key) = 0;
    virtual uint32_t favorite_set(const std::string& id, uint64_t key, bool on) = 0;
    virtual void play_event(const std::string&, const SvcEvent&, bool) {}
    virtual void lyrics_get(const std::string&, uint64_t) {}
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
                              SvcArtFile& out) = 0;
    virtual bool artist(const std::string& id, const std::string& ref, const std::string& name) = 0;
    virtual void bad(const std::string& id, const std::string& ref) = 0;
    virtual void good(const std::string& id, const std::string& ref) = 0;
    virtual void shown(uint64_t frame) = 0;
};

}
