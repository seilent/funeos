#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <utility>

#include "../lib/chglog.h"

namespace fd {

enum class SyncHand : uint8_t { Room, Offer, Data, Mark, End, Drop, Rest, Look, Shut };
enum class SyncTell : uint8_t { Room, Ready, Wrote, Good, Landed, Not, File, Shut };

struct SyncPass {
    SyncHand what = SyncHand::Offer;
    uint32_t id = 0, files = 0;
    bool area = false, discard = false;
    uint64_t offset = 0, storage = 0;
    LogEntry entry;
    std::string data;
};

struct SyncBack {
    SyncTell what = SyncTell::Ready;
    uint32_t id = 0;
    uint8_t code = 0;
    bool again = false, held = false;
    int fd = -1;
    uint64_t offset = 0, size = 0;
    int64_t mtime = -1;
    std::string text;
};

class SyncDesk {
public:
    std::function<void()> wake_main, wake_pump;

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
