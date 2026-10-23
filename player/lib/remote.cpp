#include "remote.h"
#include "index.h"
#include "util.h"

namespace fd {

uint32_t RemoteRows::add(RemoteKind kind, TrackView view)
{
    uint64_t key = hash64(view.path);
    view.valid = true;
    view.remote = true;
    view.kind = kind;
    view.id = key;
    auto it = by_key_.find(key);
    if (it != by_key_.end()) {
        rows_[it->second].view = std::move(view);
        return it->second;
    }
    if (!remote_track(next_))
        return kNone;
    uint32_t index = next_++;
    rows_[index] = Row{key, std::move(view)};
    by_key_[key] = index;
    return index;
}

uint32_t RemoteRows::find(uint64_t key) const
{
    auto it = by_key_.find(key);
    return it == by_key_.end() ? kNone : it->second;
}

const TrackView* RemoteRows::get(uint32_t index) const
{
    auto it = rows_.find(index);
    return it == rows_.end() ? nullptr : &it->second.view;
}

void RemoteRows::evict(uint32_t index)
{
    auto it = rows_.find(index);
    if (it == rows_.end())
        return;
    by_key_.erase(it->second.key);
    rows_.erase(it);
}

}
