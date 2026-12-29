#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "chglog.h"

namespace fd {

struct Took {
    std::atomic<bool> done{false};
    bool failed = false, held = false, in_use = false, want = false, copy = false;
    size_t took = 0;
    std::vector<std::pair<std::string, std::string>> no;
    std::vector<uint64_t> unfit;
    std::function<void()> end;

    void again()
    {
        done = failed = held = in_use = want = copy = false;
        took = 0;
        no.clear();
        unfit.clear();
        end = nullptr;
    }
};

inline LogPut take_entry(ChgLog& log, uint64_t scope, const LogEntry& e, bool own)
{
    if (!own)
        return log.apply(scope, log_bytes(e));
    LogItem i = e.item;
    i.flags &= kLogGone;
    i.moved = 0;
    return log.change(scope, e.kind, e.key, i, e.prov);
}

inline bool mine_later(ChgLog& log, uint64_t scope, LogKind kind, uint64_t key, uint64_t stamp, uint64_t origin)
{
    LogRec r;
    return log.find(scope, kind, key, r) && std::tie(r.hlc, r.origin) >= std::tie(stamp, origin);
}

}
