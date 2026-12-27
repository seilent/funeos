#pragma once
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "../link/svclink.h"
#include "../ui/appsmodel.h"
#include "../ui/streammodel.h"
#include "../ui/svcmodel.h"
#include "manager.h"

namespace fd {

class Marks;
class Player;

std::string svc_run_word(const SvcInfo& i, bool needs_card, bool login);
std::string svc_app_word(const SvcInfo& i, const SvcListed& l);
std::vector<SvcAppView> svc_apps(const SvcManager& svc, bool icons = true);
void svc_keep(SvcManager& m, const Player& player, const Marks& marks);
StreamModel svc_stream(const SvcManager& svc);
std::string svc_apps_word(const SvcAppView& a);
using AppsIcons = std::map<std::string, std::pair<uint32_t, std::shared_ptr<const std::string>>>;
AppsModel svc_apps_model(const SvcManager& svc, AppsIcons& icons);
std::vector<AppsDone> svc_apps_done(SvcManager& svc);

struct SvcStream : StreamSend, SvcSend, SvcArt, SvcHistory, AppsSend {
    SvcManager* m = nullptr;
    uint32_t rev = 0;
    bool sync(bool streaming, bool apps, StreamModel& out, int64_t now);
    std::function<int64_t()> clock;
    uint32_t prefs_rev = 0;
    struct Shape {
        bool known = false, needs_card = false;
        uint32_t version = 0;
        std::vector<SvcPivotView> pivots;
        std::vector<SvcSettingView> settings;
    };
    std::map<std::string, Shape> shapes;
    void clear(const std::string& id) override;
    void reset_prefs(const std::string& id) override;
    void restart(const std::string& id) override;
    void keys_shown(const std::string& id) override;
    void keys_confirm(const std::string& id, bool yes) override;
    uint32_t page_get(const std::string& id, const std::string& node, uint32_t offset, uint16_t count,
                      bool local) override;
    uint32_t search(const std::string& id, const std::string& query, uint32_t offset, uint16_t count) override;
    void pages_gone(const std::string& id) override;
    void login_start(const std::string& id) override;
    void login_phone(const std::string& id) override;
    void login_cancel(const std::string& id) override;
    SvcLogout logout(const std::string& id) override;
    uint32_t action(const std::string& id, const std::string& node, uint64_t key, uint8_t verb) override;
    void set_pref(const std::string& id, const std::string& key, const std::string& value) override;
    uint32_t favorite_get(const std::string& id, uint64_t key) override;
    uint32_t favorite_set(const std::string& id, uint64_t key, bool on) override;
    void play_event(const std::string& id, const SvcEvent& e, bool quit) override;
    void lyrics_get(const std::string& id, uint64_t key) override;
    SvcArtState cover(const std::string& id, const std::string& ref, SvcArtPrio prio, uint64_t frame,
                      SvcArtFile& out, bool large) override;
    SvcArtState peek(const std::string& id, const std::string& ref, SvcArtFile& out, bool large) const override;
    void unwant(const std::string& id, const std::string& ref) override;
    bool artist(const std::string& id, const std::string& ref, const std::string& name) override;
    void bad(const std::string& id, const std::string& ref) override;
    void good(const std::string& id, const std::string& ref) override;
    void shown(uint64_t frame) override;
    const TrackView* view(uint64_t id) const override { return m ? m->history_view(id) : nullptr; }
    std::string install(const std::string& file) override;
    void confirm(const std::string& id, const std::vector<uint8_t>& sha, bool yes) override;
    void remove(const std::string& id) override;
    uint32_t history_rev() const override { return m ? m->history_rev() : 0; }
};

bool svc_view_stopped(const SvcInfo& i);
std::vector<SvcView> svc_views(const SvcManager& svc, SvcStream& send);

struct SvcLink : LinkSvc {
    SvcManager* m = nullptr;
    std::function<int64_t()> clock;
    uint8_t keys(uint32_t session, const std::string& id, std::vector<std::pair<std::string, std::string>>&& kv,
                 int64_t until) override;
    int keys_result(const std::string& id, std::string& text) override;
    void keys_drop(const std::string& id) override;
    uint32_t login_rev() const override;
    std::vector<LinkSvcLogin> logins() const override;
    bool login_redirect(const std::string& id, uint32_t seq, const std::string& url) override;
    void login_cancel(const std::string& id, uint32_t seq) override;
    std::vector<LinkSvcInfo> services() const override;
    LinkSvcFacts facts(const std::string& id) const override;
    void login_phone(const std::string& id, bool start, bool pkce) override;
    uint8_t logout(const std::string& id, std::string& text, uint32_t& gen) override;
    int app_begin(const std::string& id, uint32_t version, uint32_t size, const std::string& sha, uint32_t& offset,
                  std::string& text) override;
    int app_data(uint32_t offset, const std::string& data) override;
    uint8_t app_end(const std::string& sha, std::string& text) override;
    void app_close() override;
    LinkAppStage app_stage() const override;
    std::vector<LinkAppState> app_states() override;
    std::string app_sha;
};

}
