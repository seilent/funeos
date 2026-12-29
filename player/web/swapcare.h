#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../lib/persist.h"
#include "cardfs.h"
#include "swap.h"

namespace fd {

constexpr int64_t kSwapAgainMs = 60000, kSwapWaitMs = 2000, kSwapJobMs = 20;

struct SwapCareOptions {
    WebCards* cards = nullptr;
    CardSwap* swap = nullptr;
    Persist* persist = nullptr;
    bool area = false;
    std::function<bool()> quiet, owed;
    std::function<std::vector<std::string>()> held;
    std::function<void(const std::vector<WebMove>&)> link;
    std::function<void(const std::vector<std::string>&)> landed;
};

class SwapCare {
public:
    explicit SwapCare(SwapCareOptions o) : o_(std::move(o)) {}

    bool waits() const { return job_ || step_ || (o_.swap->state() == SwapState::Placed && o_.quiet() && o_.swap->ready()); }
    void tick(int64_t now, uint32_t scans, bool page)
    {
        const uint64_t key = o_.cards->key();
        if (key != key_) {
            key_ = key;
            due_ = true;
            again_ = now;
            closing_ = seen_ = false;
            step_at_ = 0;
            paths_.clear();
            job_.reset();
            step_.reset();
            o_.swap->mounted();
        }
        if (!key || (job_ && !job_->ready()) || (step_ && !step_->done))
            return;
        if (job_ && job_->code && o_.swap->state() == SwapState::Unknown) {
            due_ = true;
            again_ = now + kSwapWaitMs;
        }
        if (job_ && job_->code && closing_)
            step_at_ = now + kSwapWaitMs;
        if (job_)
            seen_ = o_.swap->state() == SwapState::Open && !closing_;
        job_.reset();
        if (std::vector<std::string> m = o_.swap->take_moved(); !m.empty()) {
            o_.landed(m);
            if (ended_)
                paths_.clear();
            ended_ = false;
            paths_.insert(paths_.end(), m.begin(), m.end());
        }
        const SwapState st = o_.swap->state();
        if (st == SwapState::Placed)
            return placed(now);
        if (st == SwapState::None) {
            if (o_.swap->take_dropped() && !paths_.empty())
                o_.landed(paths_);
            ended_ = true;
        }
        if (st == SwapState::Open && !seen_) {
            due_ = seen_ = true;
            again_ = now;
        } else if (st == SwapState::None) {
            seen_ = false;
        }
        closing_ = false;
        step_.reset();
        entered_ = linked_ = false;
        if (st != SwapState::Unknown && st != SwapState::Open)
            return;
        if (due_ ? now < again_ : st == SwapState::Unknown || (scans == scans_ && !(page && now >= again_)))
            return;
        if (o_.cards->held() || o_.cards->cardfw_held() || (!o_.area && !o_.cards->writable()))
            return;
        due_ = false;
        scans_ = scans;
        again_ = now + kSwapAgainMs;
        job_ = o_.cards->settle(o_.held());
    }

private:
    struct Step {
        std::atomic<bool> done{false};
        int left = -1;
    };

    void placed(int64_t now)
    {
        if (step_) {
            entered_ = !step_->left;
            step_at_ = step_->left < 0 ? now + kSwapWaitMs : now;
            step_.reset();
        }
        if (!o_.quiet() || o_.cards->held() || now < step_at_)
            return;
        if (!entered_) {
            step_ = std::make_shared<Step>();
            o_.persist->call(
                [s = step_, w = o_.swap] {
                    s->left = w->entries();
                    s->done = true;
                });
            return;
        }
        if (!linked_ && o_.swap->record().kind == SwapKind::Names) {
            std::vector<WebMove> moves;
            const std::string head = o_.area ? kAreaPrefix : "";
            for (const SwapItem& i : o_.swap->record().items)
                moves.push_back({head + i.pair.from, head + i.pair.to});
            o_.link(moves);
        }
        linked_ = true;
        if (!o_.owed()) {
            closing_ = true;
            job_ = o_.cards->close_swap();
        }
    }

    SwapCareOptions o_;
    std::shared_ptr<WebCardJob> job_;
    std::shared_ptr<Step> step_;
    uint64_t key_ = 0;
    uint32_t scans_ = 0;
    int64_t again_ = 0, step_at_ = 0;
    std::vector<std::string> paths_;
    bool closing_ = false, seen_ = false, due_ = false, entered_ = false, linked_ = false, ended_ = false;
};

}
