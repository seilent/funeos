#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <string>

#include "../sys/a105update.h"
#include "rescue.h"

namespace fd {

class RecoveryPages {
public:
    RecoveryPages(Fonts& f, const UpdEnv& env, std::string run, std::function<void()> feed, RescueClock clock);
    ~RecoveryPages();
    RecoveryPages(const RecoveryPages&) = delete;
    RecoveryPages& operator=(const RecoveryPages&) = delete;
    bool open(RescuePage at, int64_t now, std::string& line, std::string& sub);
    bool on() const { return page_ != nullptr; }
    bool busy() const { return marked_; }
    bool detached() const { return detached_; }
    RescuePage from() const { return from_; }
    bool verb_left();
    RecoveryPage& page() { return page_->page(); }
    void event(const Event& e, int64_t now);
    void tick(int64_t now);
    int64_t wake_at(int64_t now) const;
    bool take(RescueLeft& left, bool& player);

private:
    std::string mount();
    bool unmount();
    bool card_away();
    void show(RescuePage at, int64_t now);
    void mark();

    Fonts& fonts_;
    const UpdEnv& env_;
    std::string run_;
    std::function<void()> feed_;
    RescueClock clock_;
    std::unique_ptr<Rescue> page_;
    bool marked_ = false, closing_ = false, closed_ = false, player_ = false;
    std::atomic<bool> detached_{false};
    RescuePage from_ = RescuePage::Data;
    int64_t close_at_ = 0, try_at_ = 0;
    CardProof proof_;
};

}
