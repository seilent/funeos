#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "../lib/remote.h"
#include "../net/station.h"
#include "../ui/radiomodel.h"

namespace fd {

class NetService;
class Persist;
class Player;

class Radio : public RadioSend {
public:
    Radio(NetService& net, Player& player, Persist& persist, std::string card_root);
    ~Radio() override;
    Radio(const Radio&) = delete;
    Radio& operator=(const Radio&) = delete;

    int event_fd() const { return bell_->fd; }
    void drain();
    void storage(const std::string& root) { store_.set_root(root); }
    int64_t tick(int64_t now);
    bool moved() const;
    size_t told() const { return store_.done(); }
    bool play(const std::string& typed);
    std::string note() const;

    const StationSet& stations() const override { return store_.set(); }
    uint32_t rev() const override { return store_.rev(); }
    const RadioModel& now() const override { return m_; }
    uint32_t now_rev() const override { return now_rev_; }
    uint32_t row(const std::string& url) override;
    bool clean(const std::string& typed, std::string& url, std::string& host) const override;
    bool edit(StationOp op, const std::string& url, const std::string& name, uint32_t id,
              const std::string& to) override;
    std::vector<StationDone> take_done() override { return store_.take_done(); }
    void refresh() override { store_.refresh(); }
    bool on_card() const override { return store_.root() == card_root_; }
    bool stored() const override { return !store_.root().empty(); }
    bool loaded() const override { return store_.loaded(); }

private:
    struct Bell {
        int fd;
        Bell();
        ~Bell();
        Bell(const Bell&) = delete;
        Bell& operator=(const Bell&) = delete;
        void ring() const;
    };

    TrackView view(const std::string& url) const;
    std::string name_of(const std::string& url) const;
    std::string playing_url() const;
    bool step(int dir);
    void show(const std::string& url);
    void names();

    Player& player_;
    const std::string card_root_;
    std::shared_ptr<Bell> bell_ = std::make_shared<Bell>();
    StationHub hub_;
    StationStore store_;
    RadioModel m_;
    std::string at_;
    bool heard_ = false, sounds_ = false;
    int64_t from_ = -1, gap_at_ = -1;
    uint32_t now_rev_ = 0, seen_ = 0, gaps_ = 0;
};

}
