#include "recoverypages.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/mount.h>
#include <unistd.h>

#include "../board/board.h"
#include "../lib/util.h"

namespace fd {

namespace {

constexpr int64_t kCloseTryMs = 200, kCloseMs = 60000;
constexpr int kCardTries = 5, kCardTryUs = 200000;

bool away(const char* at) { return umount(at) == 0 || errno == EINVAL || errno == ENOENT; }

}

RecoveryPages::RecoveryPages(Fonts& f, const UpdEnv& env, std::string run, std::function<void()> feed,
                             RescueClock clock)
    : fonts_(f), env_(env), run_(std::move(run)), feed_(std::move(feed)), clock_(clock)
{
    if (!verb_left() && !unmount())
        fprintf(stderr, "funeos: recovery storage of an earlier menu still mounted\n");
}

bool RecoveryPages::verb_left()
{
    RescueRun r(run_);
    return r.adopt(clock_());
}

RecoveryPages::~RecoveryPages()
{
    if (!page_)
        return;
    page_.reset();
    sync();
    if (!unmount())
        fprintf(stderr, "funeos: recovery pages left with the storage mounted\n");
}

bool RecoveryPages::unmount()
{
    bool card = card_away();
    return away(kRootData) && card;
}

bool RecoveryPages::card_away() { return upd_umount_card(board::kMount, std::string(kRootData) + "/funeos", proof_); }

std::string RecoveryPages::mount()
{
    std::string data = std::string(kRootData) + "/funeos", why;
    for (int i = 0; i < kCardTries; i++) {
        if (i)
            usleep(kCardTryUs);
        if (feed_)
            feed_();
        why = upd_mount_card_rw(env_, board::kMount, data, proof_);
        if (why != "no card" || access((env_.dev_dir + "/" + board::kCardDisk).c_str(), F_OK) != 0)
            break;
        why = "card not read";
    }
    std::string state = why.empty()                                       ? "rw"
                        : why == "no card"                                ? "none " + why
                        : !upd_mount_card(env_, board::kMount, feed_, {}) ? "none " + why
                        : why == "card not read"                          ? "ro"
                                                                          : "ro " + why;
    std::string line = state + "\n";
    if (!write_atomic(run_ + "/funeos-rescue.card", line.data(), line.size()))
        fprintf(stderr, "funeos: recovery card record not written: %s\n", strerror(errno));
    return state;
}

void RecoveryPages::show(RescuePage at, int64_t now)
{
    RescueEnv e;
    e.run = run_;
    e.data = std::string(kRootData) + "/funeos";
    e.data_mount = kRootData;
    RescueArgs a;
    a.entry = "menu";
    a.pages = true;
    page_ = std::make_unique<Rescue>(fonts_, e, a, clock_);
    page_->open_at(at, now);
    page_->page().redraw();
}

bool RecoveryPages::open(RescuePage at, int64_t now, std::string& line, std::string& sub)
{
    closing_ = closed_ = false;
    from_ = at;
    if (verb_left()) {
        show(at, now);
        mark();
        return true;
    }
    bool free = unmount();
    UpdData d = free ? upd_mount_data_rw(env_, kRootData, feed_) : UpdData::NotMounted;
    bool used = !free || (d == UpdData::NotMounted && detached_);
    line = used ? "storage still in use" : "internal storage unreadable";
    sub = used ? "try again in a minute" : "";
    if (d == UpdData::Check) {
        line = "data not mounted";
        sub = "boot funeos to check the storage";
    }
    if (d != UpdData::Ok)
        return false;
    std::string card = mount();
    detached_ = false;
    printf("funeos: recovery page %s, card %s\n", rescue_page_name(at), card.c_str());
    show(at, now);
    mark();
    return true;
}

void RecoveryPages::mark()
{
    bool want = page_ && (closing_ || page_->runner().live());
    if (want == marked_)
        return;
    marked_ = want;
    std::string f = run_ + "/funeos.writing";
    if (want ? !write_atomic(f, "", 0) : unlink(f.c_str()) != 0)
        fprintf(stderr, "funeos: recovery %s not %s: %s\n", f.c_str(), want ? "written" : "removed", strerror(errno));
}

void RecoveryPages::event(const Event& e, int64_t now)
{
    if (!page_ || closing_)
        return;
    page_->event(e, now);
    mark();
}

void RecoveryPages::tick(int64_t now)
{
    if (!page_ || closed_)
        return;
    if (!closing_) {
        page_->tick(now);
        if (page_->done() && page_->exit_code() == kRescueCard) {
            RescuePage at = page_->at() == RescuePage::Backups ? RescuePage::Data : page_->at();
            page_.reset();
            if (!card_away())
                fprintf(stderr, "funeos: recovery card not unmounted: %s\n", strerror(errno));
            printf("funeos: recovery page %s, card %s\n", rescue_page_name(at), mount().c_str());
            show(at, now);
        } else if (page_->done()) {
            player_ = false;
            for (const char* n : {"player", "player.new", "player.gone"})
                player_ = player_ || access((std::string(kRootData) + "/funeos/" + n).c_str(), F_OK) == 0;
            closing_ = true;
            close_at_ = try_at_ = now;
            sync();
        }
        mark();
    }
    if (!closing_ || now < try_at_)
        return;
    if (!unmount()) {
        if (now == close_at_)
            page_->page().working("working");
        try_at_ = now + kCloseTryMs;
        if (now - close_at_ < kCloseMs)
            return;
        sync();
        for (const char* at : {board::kMount, kRootData})
            if (!away(at) && umount2(at, MNT_DETACH) != 0)
                fprintf(stderr, "funeos: recovery %s not unmounted: %s\n", at, strerror(errno));
        detached_ = true;
        printf("funeos: recovery storage detached, still in use after %d s\n", (int)(kCloseMs / 1000));
    }
    closed_ = true;
}

int64_t RecoveryPages::wake_at(int64_t now) const
{
    if (!page_)
        return -1;
    return closed_ ? now : closing_ ? std::max(now, try_at_) : page_->wake_at(now);
}

bool RecoveryPages::take(RescueLeft& left, bool& player)
{
    if (!page_ || !closed_)
        return false;
    left = page_->left();
    player = player_;
    page_.reset();
    closing_ = closed_ = false;
    mark();
    return true;
}

}
