#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "../lib/cards.h"
#include "../lib/logseam.h"
#include "../lib/util.h"
#include "../sys/sys.h"

namespace fa {
class Engine;
}

namespace fd {

class ArtService;
class ChgLog;
class EqStore;
class Favorites;
class Library;
class Markers;
class Persist;
class Player;
class PlaylistEdits;
class Wifi;

struct Readers : SysReaders {
    Player* player = nullptr;
    fa::Engine* engine = nullptr;
    Library* library = nullptr;
    ArtService* art = nullptr;
    Persist* persist = nullptr;
    ChgLog* chglog = nullptr;
    EqStore* eq = nullptr;
    Favorites *favs = nullptr, *dislikes = nullptr;
    PlaylistEdits* edits = nullptr;
    Markers* mk = nullptr;
    Wifi* wifi = nullptr;
    CardUser* svc = nullptr;
    CardUser* web = nullptr;
    CardUser* loud = nullptr;
    std::function<void()> tags;
    std::string prefix, pause_file;
    bool safe = false, holding = false, stopped = false;
    std::atomic<bool> raw_ok_{true};
    std::atomic<uint32_t> mtp_events{0};

    void hold(HoldKind k) override;
    bool held() override;
    std::vector<SdTask> unheld() override;
    void resume(bool left) override;
    void poll() override;
    void hold_engine();
    void append(AppendKind a) override;
    void card_writable(bool on) override;
    void rescan() override;
    void raw_ok(bool ok) override { raw_ok_ = ok; }
    void pause_at(SdStep s) override;
    void card_ident(const FatVolume* v, const std::string& cid) override;
    void card_mounted(const std::string& names) override;
    void card_masked(bool on) override;
    void card_formatted(const FatVolume& v, const std::string& cid) override;
    void card_out() override;
    void card_formatting() override;
    void card_error() override;
    void mtp_paths(const std::vector<std::string>& paths, bool all) override;
    void web_paths(const std::vector<std::string>& paths, bool all, const std::vector<LogBy>& by);
    void set_web(CardUser* w);
    void mtp_end(const MtpEnd& e, bool mounted) override;
    void mtp_art() override;

private:
    bool acked(int r) const;
    void release(int r);
    void web_key();

    unsigned late_ = 0;
    bool left_ = false, same_ = false, keyed_ = false;
    std::string card_;
};

}
