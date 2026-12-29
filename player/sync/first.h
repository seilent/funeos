#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "../core/ifaces.h"
#include "bytes.h"

namespace fd {

constexpr size_t kSyncFirstCards = 16;

struct SyncFirst {
    uint64_t under = 0;
    bool whole = false, asks = false;
    std::vector<uint64_t> cards;

    bool has(uint64_t number, const std::vector<uint64_t>& ids) const
    {
        return under == number && std::all_of(ids.begin(), ids.end(), [this](uint64_t id) {
            return std::find(cards.begin(), cards.end(), id) != cards.end();
        });
    }
    void put(uint64_t number, const std::vector<uint64_t>& ids, bool all)
    {
        if (under != number)
            cards.clear();
        under = number;
        whole = all;
        for (uint64_t id : ids)
            if (std::find(cards.begin(), cards.end(), id) == cards.end())
                cards.push_back(id);
        if (cards.size() > kSyncFirstCards)
            cards.erase(cards.begin(), cards.end() - (ptrdiff_t)kSyncFirstCards);
    }
    void load(const std::string& path)
    {
        *this = SyncFirst();
        std::vector<uint8_t> b;
        std::string why;
        const SyncGot got = sync_file_read(path, kSyncFirstMagic, 1024, b, why);
        if (got == SyncGot::bad)
            fprintf(stderr, "funeos: %s: %s\n", path.c_str(), why.c_str());
        if (got != SyncGot::ok)
            return;
        SyncUnpack in(b);
        SyncFirst f;
        f.under = in.u64();
        const uint8_t bits = in.u8();
        f.whole = bits & 1;
        f.asks = bits & 2;
        for (size_t n = in.u8(); n && in.ok; n--)
            f.cards.push_back(in.u64());
        if (in.ok && in.at == in.n)
            *this = std::move(f);
    }
    bool save(const std::string& path) const
    {
        SyncPack o;
        o.u64(under);
        o.u8((uint8_t)(whole | asks << 1));
        o.u8((uint8_t)cards.size());
        for (uint64_t id : cards)
            o.u64(id);
        return sync_file_write(path, kSyncFirstMagic, o.b);
    }
};

}
