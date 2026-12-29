#pragma once
#include <atomic>
#include <cstdint>

namespace fd {

class SyncConsent {
public:
    void page(bool front)
    {
        if (front != (now_.load() != 0))
            now_ = front ? ++made_ : 0;
    }
    uint32_t now() const { return now_.load(); }
    bool is(uint32_t page) const { return page && now_.load() == page; }

private:
    std::atomic<uint32_t> now_{0};
    uint32_t made_ = 0;
};

}
