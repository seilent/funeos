#pragma once
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "../lib/arttake.h"
#include "../lib/chglog.h"
#include "../lib/taken.h"
#include "../web/swap.h"
#include "view.h"

namespace fd {

enum class SyncHand : uint8_t {
    Room,
    Offer,
    Data,
    Mark,
    End,
    Drop,
    Rest,
    Look,
    Shut,
    Own,
    Take,
    Want,
    Store,
    Names,
    Time,
    Gone
};
enum class SyncTell : uint8_t { Room, Ready, Wrote, Good, Landed, Not, Missed, File, Shut, Named };

struct SyncPass {
    SyncHand what = SyncHand::Offer;
    uint32_t id = 0, files = 0;
    bool area = false, discard = false;
    uint64_t offset = 0, storage = 0;
    LogEntry entry;
    std::string data;
    uint64_t under = 0, seen = 0;
    uint32_t run = 0;
    std::shared_ptr<ListIn> list;
    std::shared_ptr<MarksIn> marks;
    std::shared_ptr<ArtIn> art;
    uint32_t page = 0;
    bool replace = false, own = false;
    RowHad mine;
    std::vector<SwapItem> names;
};

struct SyncBack {
    SyncTell what = SyncTell::Ready;
    uint32_t id = 0;
    uint8_t code = 0;
    bool again = false, held = false, in_use = false;
    int fd = -1;
    uint64_t offset = 0, size = 0;
    int64_t mtime = -1;
    std::string text, name;
    std::vector<uint64_t> unfit, busy;
};

class SyncDesk {
public:
    std::function<void()> wake_main, wake_pump;
    std::atomic<bool> naming{false};

    void pass(SyncPass p)
    {
        {
            std::lock_guard<std::mutex> l(mu_);
            to_main_.push_back(std::move(p));
        }
        if (wake_main)
            wake_main();
    }
    void pass(SyncHand what, uint32_t id)
    {
        SyncPass p;
        p.what = what;
        p.id = id;
        pass(std::move(p));
    }
    void back(SyncBack b)
    {
        {
            std::lock_guard<std::mutex> l(mu_);
            to_pump_.push_back(std::move(b));
        }
        if (wake_pump)
            wake_pump();
    }
    std::deque<SyncPass> passed()
    {
        std::lock_guard<std::mutex> l(mu_);
        return std::exchange(to_main_, {});
    }
    std::deque<SyncBack> told()
    {
        std::lock_guard<std::mutex> l(mu_);
        return std::exchange(to_pump_, {});
    }

private:
    std::mutex mu_;
    std::deque<SyncPass> to_main_;
    std::deque<SyncBack> to_pump_;
};

}
