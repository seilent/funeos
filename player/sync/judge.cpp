#include "judge.h"

#include <algorithm>

namespace fd {

namespace {

uint64_t since_at(const SyncSet& s, SyncAt at)
{
    return at == SyncAt::Own ? s.since_of(0) : s.since_of(at == SyncAt::Card ? s.card : s.area);
}

uint64_t made(const SyncItem& i)
{
    return i.kind == LogKind::PlRow && i.time > 0 && (uint64_t)i.time < i.stamp ? (uint64_t)i.time : i.stamp;
}

SyncVerdict one_side(const SyncRule& r, const SyncItem& mine, const SyncItem& theirs)
{
    bool sync = r.take == SyncTake::Sync, primary = r.take == SyncTake::Primary;
    const uint64_t t = made(theirs), m = made(mine);
    bool later = t != m ? t > m : theirs.origin > mine.origin;
    bool own = !sync_later(theirs, mine);
    if (theirs.live()) {
        if (mine.state == SyncState::None)
            return {SyncDo::Add, false};
        if (mine.state == SyncState::Gone) {
            if (primary)
                return {SyncDo::Add, own};
            bool kept_off = sync_fetched_kind(theirs.kind) && theirs.fetched() && !mine.fetched();
            bool chosen = sync_fetched_kind(theirs.kind) && !theirs.fetched() && mine.fetched();
            bool add = sync && theirs.acts() && !kept_off && (later || chosen);
            return {add ? SyncDo::Add : SyncDo::Nothing, add && own};
        }
        return {sync && later ? SyncDo::Add : SyncDo::Nothing, false};
    }
    if (mine.live()) {
        if (!r.full || !r.removes || theirs.state == SyncState::Off || sync_valued_kind(mine.kind))
            return {};
        if (theirs.state == SyncState::Gone) {
            if (primary)
                return {SyncDo::Remove, own};
            if (!sync || !theirs.acts())
                return {};
            if (later)
                return {sync_fetched_kind(mine.kind) && theirs.fetched() && !mine.fetched() ? SyncDo::Nothing
                                                                                            : SyncDo::Remove,
                        own};
            bool chosen = sync_fetched_kind(mine.kind) && mine.fetched() && !theirs.fetched();
            return {chosen ? SyncDo::Remove : SyncDo::Nothing, chosen};
        }
        if (primary && !sync_fetched_kind(mine.kind))
            return {SyncDo::Confirm, true};
        return {};
    }
    if (mine.state == SyncState::None && theirs.state == SyncState::Gone && sync && r.full && theirs.acts() &&
        (theirs.flags & kSyncWhole))
        return {SyncDo::Note, false};
    return {};
}

}

bool sync_acts(const SyncGroup& g, const SyncMember& holder, const SyncMember& other, const SyncItem& i,
               SyncAt other_at, bool other_has, bool both, uint64_t lifted)
{
    const SyncMember* maker = holder.set.unit == i.origin ? &holder : g.maker(i.origin);
    if (!maker)
        maker = &holder;
    SyncKnew k = maker->set.knew(i.stamp);
    if (!i.stamp || (k != SyncKnew::Sync && k != SyncKnew::Me))
        return false;
    uint64_t low = std::max({maker->admitted, other.admitted, since_at(holder.set, i.at)});
    low = std::max(low, other_has || i.at == SyncAt::Own ? since_at(other.set, i.at == SyncAt::Own ? i.at : other_at)
                                                         : std::max(since_at(other.set, SyncAt::Card),
                                                                    since_at(other.set, SyncAt::Area)));
    if (maker != &holder)
        low = std::max(low, i.at == SyncAt::Own ? maker->set.since_of(0) : maker->set.newest_since());
    const uint64_t at = both ? i.stamp : made(i);
    return at >= low && at > lifted;
}

bool sync_later(const SyncItem& a, const SyncItem& b)
{
    return a.stamp != b.stamp ? a.stamp > b.stamp : a.origin > b.origin;
}

bool sync_same(const SyncItem& a, const SyncItem& b, bool& sure)
{
    sure = true;
    if (a.size != b.size)
        return false;
    if (!sync_file_kind(a.kind))
        return a.crc == b.crc || !a.crc || !b.crc;
    if (a.time >> 1 == b.time >> 1) {
        if (a.crc && b.crc)
            return a.crc == b.crc;
        if (!a.crc && !b.crc)
            return true;
    }
    sure = false;
    return false;
}

SyncVerdict sync_judge(const SyncRule& r, const SyncItem& mine, const SyncItem& theirs, SyncSum sum)
{
    bool sync = r.take == SyncTake::Sync, primary = r.take == SyncTake::Primary;
    SyncItem empty;
    const SyncItem* m = &mine;
    if (sync_valued_kind(theirs.kind) && theirs.live() && !mine.live()) {
        empty.kind = theirs.kind;
        empty.state = SyncState::Live;
        empty.stamp = mine.stamp;
        empty.origin = mine.origin;
        empty.size = ~theirs.size;
        m = &empty;
    }
    if (!m->live() || !theirs.live())
        return one_side(r, *m, theirs);
    if (m->stamp && m->stamp == theirs.stamp && m->origin == theirs.origin)
        return {};
    bool later = sync_later(theirs, *m), wins = later && theirs.acts(), sure = true;
    bool same = sync_same(*m, theirs, sure);
    if (!m->acts() && !theirs.acts() && (same || (sync_file_kind(m->kind) && m->size == theirs.size)))
        return {!m->stamp && theirs.stamp ? SyncDo::Stamp : SyncDo::Nothing, false};
    if (sync && sync_fetched_kind(m->kind) && m->fetched() != theirs.fetched())
        wins = !theirs.fetched() && theirs.acts();
    if (sync && m->kind == LogKind::Book && m->time && theirs.time && m->time != theirs.time)
        wins = theirs.time > m->time;
    if (same)
        return {(later && theirs.acts()) || !m->stamp ? SyncDo::Stamp : SyncDo::Nothing, false};
    if (theirs.bare() && !m->bare())
        return {};
    if (!primary && !(sync && wins)) {
        bool differ = sync && sync_file_kind(m->kind) && !m->acts() && !theirs.acts() && m->size != theirs.size;
        return {differ ? SyncDo::Differ : SyncDo::Nothing, false};
    }
    if (!sure && sum != SyncSum::Other) {
        if (sum == SyncSum::Unknown)
            return {SyncDo::Ask, false};
        bool take = (later && theirs.acts()) || !m->stamp;
        return {take || primary ? SyncDo::Stamp : SyncDo::Nothing, !take && primary};
    }
    return {SyncDo::Replace, !later};
}

}
