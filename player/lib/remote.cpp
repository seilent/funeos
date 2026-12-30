#include "remote.h"
#include "index.h"
#include "util.h"

#include <algorithm>
#include <cstdio>

namespace fd {

namespace {

size_t chunk(size_t n) { return std::max(4 * sizeof(size_t), (n + sizeof(size_t) + 15) / 16 * 16); }

size_t heap_of(const std::string& s) { return s.capacity() > 15 ? chunk(s.capacity() + 1) : 0; }

size_t heap_of(const std::vector<std::string>& v)
{
    size_t n = v.capacity() ? chunk(v.capacity() * sizeof(std::string)) : 0;
    for (const std::string& s : v)
        n += heap_of(s);
    return n;
}

template <class P> constexpr size_t node()
{
    return (sizeof(void*) + alignof(P) - 1) / alignof(P) * alignof(P) + sizeof(P);
}

}

size_t remote_budget(RemoteKind kind) { return kind == RemoteKind::Phone ? kRemotePhoneBytes : kRemoteServiceBytes; }

size_t RemoteRows::row_bytes(const TrackView& v)
{
    size_t n = chunk(node<std::pair<const uint32_t, Row>>()) + chunk(node<std::pair<const uint64_t, uint32_t>>()) +
               4 * sizeof(void*);
    for (const std::string* s :
         {&v.path, &v.title, &v.artist, &v.album, &v.album_artist, &v.art, &v.lyrics, &v.service, &v.artist_art})
        n += heap_of(*s);
    return n + heap_of(v.artists) + heap_of(v.mbids);
}

uint32_t RemoteRows::put(RemoteKind kind, TrackView view)
{
    uint64_t key = hash64(view.path);
    view.valid = true;
    view.remote = true;
    view.kind = kind;
    view.id = key;
    size_t bytes = row_bytes(view);
    if (bytes > remote_budget(kind) / 16)
        return kNone;
    uint32_t index;
    auto it = by_key_.find(key);
    if (it != by_key_.end()) {
        index = it->second;
        Row& r = rows_[index];
        if (r.view.kind != kind)
            return kNone;
        use_[(size_t)kind].bytes -= r.bytes;
        r.view = std::move(view);
        r.bytes = bytes;
        r.age = age_++;
    } else {
        if (!remote_track(next_))
            return kNone;
        index = next_++;
        rows_[index] = Row{key, bytes, age_++, std::move(view)};
        by_key_[key] = index;
    }
    use_[(size_t)kind].bytes += bytes;
    return index;
}

uint32_t RemoteRows::add(RemoteKind kind, TrackView view)
{
    uint32_t index = put(kind, std::move(view));
    const Use& u = use_[(size_t)kind];
    if (index != kNone && u.bytes > remote_budget(kind) && u.bytes >= u.mark)
        trim(kind, {index});
    return index;
}

std::vector<uint32_t> RemoteRows::add_batch(RemoteKind kind, const std::vector<TrackView>& views)
{
    std::vector<uint32_t> out;
    out.reserve(views.size());
    for (const TrackView& v : views)
        out.push_back(put(kind, v));
    const Use& u = use_[(size_t)kind];
    if (u.bytes > remote_budget(kind) && u.bytes >= u.mark)
        trim(kind, out);
    return out;
}

size_t RemoteRows::trim(RemoteKind kind, const std::vector<uint32_t>& keep)
{
    Use& u = use_[(size_t)kind];
    size_t budget = remote_budget(kind), low = budget - budget / 8;
    size_t gone = 0;
    if (u.bytes > low) {
        RemoteHeld held;
        if (held_)
            held_(held);
        held.rows.insert(keep.begin(), keep.end());
        std::vector<std::pair<uint64_t, uint32_t>> old;
        for (const auto& r : rows_)
            if (r.second.view.kind == kind && !held.rows.count(r.first) && !held.keys.count(r.second.key))
                old.push_back({r.second.age, r.first});
        std::sort(old.begin(), old.end());
        for (const auto& o : old) {
            if (u.bytes <= low)
                break;
            evict(o.second);
            gone++;
        }
    }
    u.mark = u.bytes > low ? std::max(budget, u.bytes) + budget / 8 : budget;
    if (u.bytes <= budget) {
        u.over = false;
    } else if (!u.over) {
        u.over = true;
        fprintf(stderr, "funeos: %s rows held past the budget, %zu of %zu B kept\n",
                kind == RemoteKind::Phone     ? "phone"
                : kind == RemoteKind::Service ? "service"
                                              : "station",
                u.bytes, budget);
    }
    return gone;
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
    RemoteKind kind = it->second.view.kind;
    Use& u = use_[(size_t)kind];
    u.bytes -= it->second.bytes;
    if (u.bytes < remote_budget(kind))
        u.mark = std::min(u.mark, remote_budget(kind));
    by_key_.erase(it->second.key);
    rows_.erase(it);
}

}
