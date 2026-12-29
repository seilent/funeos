#include "plan.h"

#include <algorithm>
#include <iterator>
#include <tuple>
#include <unordered_map>

#include "../lib/playlists.h"
#include "../lib/taken.h"
#include "../lib/util.h"

namespace fd {

namespace {

constexpr uint32_t kTakeSongs = 50, kTakeMarks = 50;

std::unordered_multimap<uint64_t, uint32_t> by_fold(const std::vector<SyncDir>& dirs)
{
    std::unordered_multimap<uint64_t, uint32_t> m;
    for (uint32_t d = 1; d < dirs.size(); d++)
        if (dirs[d].live)
            m.emplace(dirs[d].fold, d);
    return m;
}

uint64_t gone_at(const SyncTable& t, uint64_t exact)
{
    const SyncDir* d = t.dir(exact);
    return d ? d->gone : 0;
}

bool fixed_dir(const std::string& path)
{
    std::string dir = dir_of(kFavoritesFile);
    return path == dir;
}

uint64_t gone_file(const SyncTable& t, uint64_t key)
{
    const SyncItem* i = t.find(LogKind::File, key);
    return i && i->state == SyncState::Gone ? i->stamp : 0;
}

bool other_stays(SyncTake take, uint64_t mine_gone, uint64_t other_gone, const std::string& mine,
                 const std::string& other)
{
    if (fixed_dir(mine) || fixed_dir(other))
        return fixed_dir(other);
    if (take == SyncTake::Primary)
        return true;
    return mine_gone != other_gone ? mine_gone > other_gone : other < mine;
}

std::unordered_set<uint64_t> twins_only_here(const SyncTable& mine, const SyncTable& theirs, LogKind kind)
{
    std::unordered_set<uint64_t> out;
    bool file = kind == LogKind::File;
    const std::vector<SyncTwin>&a = file ? mine.twins() : mine.lists(), &b = file ? theirs.twins() : theirs.lists();
    for (size_t i = 0, j = 0; i < a.size() && j < b.size();) {
        if (a[i].fold != b[j].fold) {
            a[i].fold < b[j].fold ? i++ : j++;
            continue;
        }
        bool here = false;
        uint64_t fold = a[i].fold;
        for (; j < b.size() && b[j].fold == fold; j++) {
            const SyncItem* x = mine.find(kind, theirs.items()[b[j].item].key);
            here = here || (x && x->live());
        }
        for (; i < a.size() && a[i].fold == fold; i++)
            if (!here)
                out.insert(mine.items()[a[i].item].key);
    }
    return out;
}

void count(SyncCounts& n, const SyncItem& mine, const SyncItem& theirs, SyncStep s)
{
    LogKind k = theirs.kind;
    if (k == LogKind::ArtBlock)
        return;
    bool loss = s == SyncStep::Remove || s == SyncStep::Replace;
    if (loss && sync_fetched_kind(k) && mine.live() && !mine.fetched())
        n.chosen++;
    if (k == LogKind::Setting) {
        n.settings += loss || s == SyncStep::Add;
    } else if (k == LogKind::Preset || k == LogKind::EqFile) {
        n.eq += loss || s == SyncStep::Add;
    } else if (k == LogKind::File) {
        n.add += s == SyncStep::Add;
        n.replace += s == SyncStep::Replace;
        n.remove += s == SyncStep::Remove;
        n.bytes += s == SyncStep::Add || s == SyncStep::Replace ? theirs.size : 0;
    } else if (s == SyncStep::Replace && !sync_fetched_kind(k) && k != LogKind::Playlist) {
        n.marks_replace++;
    } else if (s == SyncStep::Remove) {
        (k == LogKind::Playlist    ? n.lists_remove
         : sync_fetched_kind(k)    ? n.fetched_remove
                                   : n.marks_remove)++;
    } else {
        n.other_add += s == SyncStep::Add || s == SyncStep::Replace;
    }
}

}

bool sync_fixed_list(uint64_t list)
{
    static const uint64_t fixed[] = {hash64(kFavoritesFile), hash64(kDislikedFile)};
    return list == fixed[0] || list == fixed[1];
}

std::vector<bool> sync_differ(const SyncSums& a, const SyncSums& b)
{
    std::vector<bool> v(kSyncGroups);
    for (size_t i = 0; i < kSyncGroups; i++)
        v[i] = a[i] != b[i];
    return v;
}

std::vector<SyncRename> sync_names(SyncTake take, SyncTable& mine, const SyncTable& theirs,
                                   const std::vector<bool>& differ, const SyncNameOf& mine_name)
{
    std::vector<SyncRename> out;
    mine.mark_shared(differ);
    const std::vector<SyncDir>&md = mine.dirs(), &td = theirs.dirs();
    auto here = by_fold(md), there = by_fold(td);
    std::unordered_set<uint64_t> moved, single;
    std::vector<std::pair<uint32_t, uint32_t>> pairs;
    for (const auto& h : here) {
        const SyncDir& d = md[h.second];
        auto [a, b] = there.equal_range(d.fold);
        uint32_t other = 0;
        bool both = d.shared;
        for (auto it = a; it != b; ++it)
            if (td[it->second].exact == d.exact)
                both = true;
            else if (!other || td[it->second].exact < td[other].exact)
                other = it->second;
        if (other && !both)
            pairs.push_back({h.second, other});
    }
    std::sort(pairs.begin(), pairs.end(), [&](const auto& x, const auto& y) { return x.first < y.first; });
    for (const auto& p : pairs) {
        const SyncDir &d = md[p.first], &o = td[p.second];
        bool in_single = single.count(md[d.up].exact) && md[d.up].fold == td[o.up].fold;
        bool two = false;
        auto [a, b] = here.equal_range(d.fold);
        for (auto it = a; it != b; ++it)
            two = two || md[it->second].exact != d.exact;
        if (md[d.up].exact != td[o.up].exact && !in_single)
            continue;
        uint64_t mine_gone = std::max(d.gone, gone_at(theirs, d.exact)), other_gone = std::max(o.gone, gone_at(mine, o.exact));
        if (!in_single &&
            !other_stays(take, mine_gone, other_gone, mine.dir_path(p.first), theirs.dir_path(p.second)))
            continue;
        if (two) {
            single.insert(d.exact);
            continue;
        }
        bool inside = false;
        for (uint32_t u = d.up; u; u = md[u].up)
            inside = inside || moved.count(md[u].exact);
        if (inside)
            continue;
        moved.insert(d.exact);
        out.push_back({mine.dir_path(p.first), theirs.dir_path(p.second), true});
    }
    const std::vector<SyncTwin>&mt = mine.twins(), &tt = theirs.twins();
    for (size_t i = 0, j = 0; i < mt.size() && j < tt.size();) {
        if (mt[i].fold != tt[j].fold) {
            mt[i].fold < tt[j].fold ? i++ : j++;
            continue;
        }
        size_t ie = i, je = j;
        while (ie < mt.size() && mt[ie].fold == mt[i].fold)
            ie++;
        while (je < tt.size() && tt[je].fold == tt[j].fold)
            je++;
        const SyncItem &m = mine.items()[mt[i].item], &t = theirs.items()[tt[j].item];
        const SyncDir &d = md[mt[i].dir], &o = td[tt[j].dir];
        bool one = ie - i == 1 && je - j == 1 && m.key != t.key && differ[sync_group_of(LogKind::File, m.key)];
        bool same_dir = d.exact == o.exact, alone = single.count(d.exact);
        if (one && (same_dir || alone)) {
            const std::string* to = theirs.name_of(t.key);
            std::string from = mine_name(m.key);
            uint64_t mine_gone = std::max(gone_file(mine, m.key), gone_file(theirs, m.key));
            uint64_t other_gone = std::max(gone_file(theirs, t.key), gone_file(mine, t.key));
            if (to && !from.empty() && (alone || other_stays(take, mine_gone, other_gone, from, *to)))
                out.push_back({from, *to, false});
        }
        i = ie;
        j = je;
    }
    return out;
}

namespace {

class Planner {
public:
    Planner(const SyncRule& r, const SyncTable& mine, const SyncTable& theirs, const std::vector<bool>& differ,
            const SyncAnswers& answers)
        : r_(r), mine_(mine), theirs_(theirs), differ_(differ), answers_(answers)
    {
    }
    SyncPlan run();

private:
    static SyncItem none(LogKind k, uint64_t key)
    {
        SyncItem i;
        i.kind = k;
        i.key = key;
        return i;
    }
    SyncItem at(const SyncTable& t, LogKind k, uint64_t key) const
    {
        const SyncItem* i = t.find(k, key);
        return i ? *i : none(k, key);
    }
    bool open_group(LogKind k, uint64_t key) const { return differ_[sync_group_of(k, key)]; }
    SyncVerdict verdict(const SyncItem& m, const SyncItem& t) const;
    const SyncTwin* twin(LogKind k, uint64_t key) const;
    bool in_way(LogKind k, uint64_t key) const;
    SyncAt lands(uint32_t dir) const;
    void renames();
    void lists();
    bool row_stays_out(const SyncItem& t) const;
    bool row_said(const SyncItem& m, const SyncItem& t) const;
    bool full_stays(const SyncItem& m, const SyncItem& t) const;
    void sides();
    bool kept_mark(const SyncItem& m, const SyncItem& t) const;
    void one(const SyncItem& m, const SyncItem& t);
    void put(const SyncItem& m, const SyncItem& t, SyncStep s, bool own, uint64_t from = 0);

    const SyncRule& r_;
    const SyncTable &mine_, &theirs_;
    const std::vector<bool>& differ_;
    const SyncAnswers& answers_;
    std::vector<std::pair<uint64_t, uint32_t>> file_at_, list_at_;
    std::unordered_map<uint64_t, uint64_t> dir_here_, new_of_;
    std::unordered_set<uint64_t> only_here_, lists_here_, kept_, renamed_, stay_, lists_gone_, lists_kept_, files_gone_,
        lost_;
    std::vector<SyncWork> gain_, loss_;
    bool short_ = false;
    SyncPlan p_;
};

SyncVerdict Planner::verdict(const SyncItem& m, const SyncItem& t) const
{
    SyncSum s = SyncSum::Unknown;
    if (t.kind == LogKind::File) {
        auto a = answers_.same.find({t.key, m.stamp, t.stamp, m.at});
        s = a == answers_.same.end() ? SyncSum::Unknown : a->second ? SyncSum::Same : SyncSum::Other;
    }
    SyncVerdict v = sync_judge(r_, m, t, s);
    const bool asked = m.kind == LogKind::File || m.kind == LogKind::Playlist;
    if (v.what == SyncDo::Confirm && (!asked || answers_.gone.count(SyncAnswers::id(m.kind, m.key))))
        v.what = SyncDo::Remove;
    if (v.what == SyncDo::Differ &&
        std::binary_search(answers_.use.begin(), answers_.use.end(),
                           SyncLoss{t.kind, SyncStep::Replace, t.key, t.stamp, t.origin, m.stamp, m.origin}))
        v = {SyncDo::Replace, true};
    return v;
}

const SyncTwin* Planner::twin(LogKind k, uint64_t key) const
{
    bool file = k == LogKind::File;
    const auto& at = file ? file_at_ : list_at_;
    auto it = std::lower_bound(at.begin(), at.end(), std::make_pair(key, 0u));
    return it == at.end() || it->first != key ? nullptr : &(file ? theirs_.twins() : theirs_.lists())[it->second];
}

SyncAt Planner::lands(uint32_t dir) const
{
    const SyncDir* d = dir ? mine_.dir(theirs_.dirs()[dir].exact) : &mine_.dirs()[0];
    bool card = d && d->at >> (uint8_t)SyncAt::Card & 1, area = d && d->at >> (uint8_t)SyncAt::Area & 1;
    return (card == area ? r_.area : area) ? SyncAt::Area : SyncAt::Card;
}

bool Planner::in_way(LogKind k, uint64_t key) const
{
    bool file = k == LogKind::File;
    const SyncTwin* at = twin(k, key);
    if (!at)
        return false;
    const SyncTwin& t = *at;
    const std::vector<SyncTwin>& here = file ? mine_.twins() : mine_.lists();
    auto h = std::lower_bound(here.begin(), here.end(), t.fold, [](const SyncTwin& a, uint64_t f) { return a.fold < f; });
    for (; h != here.end() && h->fold == t.fold; ++h)
        if (mine_.items()[h->item].key != key)
            return true;
    for (uint32_t d = t.dir; d; d = theirs_.dirs()[d].up) {
        const SyncDir& x = theirs_.dirs()[d];
        auto f = dir_here_.find(x.fold);
        if (f != dir_here_.end() && f->second != x.exact)
            return true;
    }
    return false;
}

void Planner::renames()
{
    for (const SyncItem& t : theirs_.items()) {
        if (t.kind != LogKind::File || !t.live() || (t.flags & kSyncSecond))
            continue;
        uint64_t old = theirs_.moved_from(t.key);
        SyncItem have = at(mine_, LogKind::File, t.key), m = at(mine_, LogKind::File, old);
        if (!old || have.live() || !m.live())
            continue;
        if (verdict(have, t).what != SyncDo::Add)
            continue;
        stay_.insert(old);
        SyncItem o = at(theirs_, LogKind::File, old);
        if (m.size != t.size || m.time >> 1 != t.time >> 1 || o.live() || !open_group(LogKind::File, old) ||
            in_way(LogKind::File, t.key) || renamed_.count(old))
            continue;
        if (verdict(m, o).what == SyncDo::Remove) {
            new_of_[t.key] = old;
            renamed_.insert(old);
        } else {
            kept_.insert(t.key);
        }
    }
}

void Planner::lists()
{
    for (const SyncItem& m : mine_.items())
        if (m.kind == LogKind::Playlist && m.live() && open_group(m.kind, m.key) && !lists_here_.count(m.key) &&
            !sync_fixed_list(m.key) && verdict(m, at(theirs_, m.kind, m.key)).what == SyncDo::Remove)
            lists_gone_.insert(m.key);
    if (r_.take != SyncTake::Sync || lists_gone_.empty())
        return;
    for (const SyncItem& m : mine_.items()) {
        uint64_t list = m.kind == LogKind::PlRow ? mine_.list_of(m.key) : 0;
        SyncItem act = m;
        act.stamp = m.time > 0 ? std::min(m.stamp, (uint64_t)m.time) : m.stamp;
        if (list && lists_gone_.count(list) && sync_later(act, at(theirs_, LogKind::Playlist, list)))
            lists_kept_.insert(list);
    }
    for (const SyncItem& m : mine_.items()) {
        uint64_t list = m.kind == LogKind::Playlist ? m.key : m.kind == LogKind::PlRow ? mine_.list_of(m.key) : 0;
        if (m.live() && list && lists_kept_.count(list))
            put(m, m, SyncStep::Stamp, true);
    }
}

bool Planner::row_stays_out(const SyncItem& t) const
{
    if (t.kind != LogKind::PlRow || !t.live())
        return false;
    uint64_t list = theirs_.list_of(t.key);
    SyncItem l = at(mine_, LogKind::Playlist, list);
    if (l.live() || sync_fixed_list(list))
        return false;
    return in_way(LogKind::Playlist, list) || verdict(l, at(theirs_, LogKind::Playlist, list)).what != SyncDo::Add;
}

bool Planner::row_said(const SyncItem& m, const SyncItem& t) const
{
    uint64_t list = mine_.list_of(m.key);
    if (lists_here_.count(list) || lists_gone_.count(list))
        return false;
    return t.state != SyncState::None || theirs_.find(LogKind::Playlist, list) ||
           answers_.gone.count(SyncAnswers::id(LogKind::Playlist, list));
}

bool Planner::full_stays(const SyncItem& m, const SyncItem& t) const
{
    const SyncItem* full = m.kind == LogKind::Artist ? mine_.find(LogKind::Source, m.key) : nullptr;
    if (!full || !full->live())
        return false;
    SyncItem gone = t;
    gone.kind = LogKind::Source;
    return at(theirs_, LogKind::Source, m.key).live() || sync_judge(r_, *full, gone).what != SyncDo::Remove;
}

bool Planner::kept_mark(const SyncItem& m, const SyncItem& t) const
{
    if (m.kind != LogKind::Pin && m.kind != LogKind::Offset && m.kind != LogKind::Lyric)
        return false;
    uint64_t song = m.key;
    const SyncItem* f = mine_.find(LogKind::File, song);
    if (!f) {
        song = mine_.song_of(m.kind, m.key);
        f = mine_.find(LogKind::File, song);
    }
    if (!f || !f->live() || renamed_.count(song) || files_gone_.count(song))
        return false;
    return stay_.count(song) || only_here_.count(song) || (t.flags & kSyncMoved);
}

void Planner::put(const SyncItem& m, const SyncItem& t, SyncStep s, bool own, uint64_t from)
{
    bool loss = s == SyncStep::Remove || s == SyncStep::Replace;
    if (!loss || t.kind != LogKind::File || lost_.insert(t.key).second)
        count(p_.n, m, t, s);
    std::vector<SyncWork>& to = loss ? loss_ : gain_;
    if (to.size() >= kSyncWorkMax) {
        p_.more = true;
        short_ = short_ || !loss;
        return;
    }
    SyncAt at = m.state == SyncState::None ? t.at : m.at;
    if (t.kind == LogKind::File && s == SyncStep::Add) {
        const SyncTwin* w = twin(t.kind, t.key);
        from = w ? w->dir : 0;
        at = lands((uint32_t)from);
        p_.need[at == SyncAt::Area] += t.size;
        p_.files[at == SyncAt::Area]++;
    }
    to.push_back({t.key, t.stamp, t.origin, from, t.kind, s, at, own, SyncWith::None, false, false});
}

void Planner::one(const SyncItem& m, const SyncItem& t)
{
    SyncVerdict v = verdict(m, t);
    bool file = t.kind == LogKind::File, second = m.flags & kSyncSecond;
    switch (v.what) {
    case SyncDo::Nothing:
        return;
    case SyncDo::Stamp:
        return put(m, t, SyncStep::Stamp, v.own);
    case SyncDo::Note:
        return put(m, t, SyncStep::Note, v.own);
    case SyncDo::Add:
        if (file && new_of_.count(t.key)) {
            p_.n.rename++;
            return put(m, t, SyncStep::Rename, v.own, new_of_[t.key]);
        }
        if (file && kept_.count(t.key)) {
            p_.n.held++;
            return;
        }
        if ((file || t.kind == LogKind::Playlist) && in_way(t.kind, t.key)) {
            p_.n.clash++;
            p_.clash.push_back(t.key);
            return;
        }
        if (row_stays_out(t))
            return;
        if (file && answers_.no_room.count(t.key)) {
            p_.n.no_room++;
            return;
        }
        return put(m, t, SyncStep::Add, v.own);
    case SyncDo::Replace:
        if (row_stays_out(t))
            return;
        return put(m, t, SyncStep::Replace, v.own);
    case SyncDo::Remove:
    case SyncDo::Confirm: {
        if (m.kind == LogKind::ArtBlock)
            return;
        if (file && (only_here_.count(m.key) || (v.what == SyncDo::Remove && stay_.count(m.key))))
            return;
        if (m.kind == LogKind::Playlist && (lists_here_.count(m.key) || lists_kept_.count(m.key)))
            return;
        if (m.kind == LogKind::PlRow && !row_said(m, t))
            return;
        if (m.kind == LogKind::Playlist && sync_fixed_list(m.key) && v.what == SyncDo::Remove)
            return;
        if (kept_mark(m, t) || full_stays(m, t))
            return;
        if (v.what == SyncDo::Confirm) {
            p_.n.confirm++;
            p_.confirm.push_back({m.kind, m.key});
            return;
        }
        SyncItem as = t;
        as.key = m.key;
        as.kind = m.kind;
        if (file)
            files_gone_.insert(m.key);
        return put(m, as, SyncStep::Remove, v.own);
    }
    case SyncDo::Ask:
        p_.n.ask++;
        p_.ask.push_back({t.key, m.stamp, t.stamp, m.at});
        return;
    case SyncDo::Differ:
        if (second)
            return;
        p_.n.differ++;
        p_.differ.push_back(t.key);
        return;
    }
}

void Planner::sides()
{
    struct Dir {
        uint32_t songs = 0, go = 0, left = 0;
    };
    struct Place {
        uint32_t dir = 0;
        uint64_t stem = 0;
        bool side = false;
    };
    std::unordered_set<uint64_t> in;
    for (const SyncWork& w : loss_)
        if (w.kind == LogKind::File)
            in.insert(w.key);
    if (in.empty())
        return;
    std::unordered_map<uint32_t, Dir> dirs;
    std::unordered_map<uint64_t, std::vector<uint64_t>> stems;
    std::unordered_map<uint64_t, Place> places;
    const std::vector<SyncItem>& items = mine_.items();
    for (const SyncTwin& t : mine_.twins())
        if (in.count(items[t.item].key))
            dirs[t.dir];
    for (const SyncTwin& t : mine_.twins()) {
        const SyncItem& i = items[t.item];
        auto d = dirs.find(t.dir);
        if (d == dirs.end())
            continue;
        const bool side = i.flags & kSyncSide;
        const uint64_t stem = (uint64_t)t.dir << 32 | t.stem;
        if (in.count(i.key))
            places[i.key] = {t.dir, stem, side};
        if (side)
            continue;
        d->second.songs++;
        d->second.go += lost_.count(i.key) != 0;
        d->second.left += lost_.count(i.key) && !in.count(i.key);
        stems[stem].push_back(i.key);
    }
    std::unordered_set<uint64_t> once;
    auto waits = [&](SyncWork& w) {
        auto p = w.kind == LogKind::File ? places.find(w.key) : places.end();
        if (p == places.end())
            return false;
        const Place& at = p->second;
        const Dir& d = dirs[at.dir];
        w.from = mine_.dirs()[at.dir].exact;
        if (!at.side)
            return false;
        auto of = stems.find(at.stem);
        const bool own = of != stems.end();
        const bool song = own && std::all_of(of->second.begin(), of->second.end(),
                                             [this](uint64_t k) { return lost_.count(k) != 0; });
        const bool folder = !own && d.go && d.go == d.songs;
        w.with = song ? SyncWith::Song : folder ? SyncWith::Folder : SyncWith::None;
        if (w.with != SyncWith::None && once.insert(w.key).second)
            (w.step == SyncStep::Remove ? p_.n.remove : p_.n.replace)--;
        if (!song)
            return folder && d.left;
        for (uint64_t k : of->second)
            p_.sides.push_back({w.key, k});
        return std::any_of(of->second.begin(), of->second.end(), [&](uint64_t k) { return !in.count(k); });
    };
    std::vector<SyncWork> go;
    for (SyncWork& w : loss_)
        if (!waits(w))
            go.push_back(w);
    loss_ = std::move(go);
    std::sort(p_.sides.begin(), p_.sides.end());
    auto first = std::stable_partition(loss_.begin(), loss_.end(), [](const SyncWork& w) {
        return w.kind != LogKind::File || w.step != SyncStep::Remove;
    });
    auto rank = [&](const SyncWork& w) {
        const Place& at = places[w.key];
        const int part = w.with == SyncWith::Folder ? 2 : at.side && w.with == SyncWith::None ? 0 : 1;
        return std::make_tuple(w.at, w.from, part, at.stem, at.side, w.key);
    };
    std::sort(first, loss_.end(), [&](const SyncWork& a, const SyncWork& b) { return rank(a) < rank(b); });
    for (auto a = first; a != loss_.end(); ++a) {
        auto next = a + 1;
        a->tie = next != loss_.end() && next->at == a->at && next->from == a->from &&
                 (next->with == SyncWith::Folder ||
                  (next->with == SyncWith::Song && places[next->key].stem == places[a->key].stem));
    }
}

SyncPlan Planner::run()
{
    for (const SyncTwin& t : theirs_.twins())
        file_at_.push_back({theirs_.items()[t.item].key, (uint32_t)(&t - theirs_.twins().data())});
    for (const SyncTwin& t : theirs_.lists())
        list_at_.push_back({theirs_.items()[t.item].key, (uint32_t)(&t - theirs_.lists().data())});
    std::sort(file_at_.begin(), file_at_.end());
    std::sort(list_at_.begin(), list_at_.end());
    for (const SyncDir& d : mine_.dirs())
        if (d.live) {
            auto it = dir_here_.emplace(d.fold, d.exact).first;
            if (it->second != d.exact)
                it->second = 0;
        }
    only_here_ = twins_only_here(mine_, theirs_, LogKind::File);
    lists_here_ = twins_only_here(mine_, theirs_, LogKind::Playlist);
    renames();
    lists();
    for (const SyncItem& t : theirs_.items())
        if (!(t.flags & kSyncSecond))
            one(at(mine_, t.kind, t.key), t);
    for (const SyncItem& m : mine_.items()) {
        const SyncItem* t = theirs_.find(m.kind, m.key);
        bool open = open_group(m.kind, m.key);
        if (m.flags & kSyncSecond) {
            if (t || !open)
                one(m, t ? *t : at(mine_, m.kind, m.key));
            continue;
        }
        if (t || !open)
            continue;
        one(m, none(m.kind, m.key));
    }
    sides();
    auto by_step = [](const SyncWork& a, const SyncWork& b) {
        auto rank = [](const SyncWork& w) {
            bool song = w.step == SyncStep::Add && w.kind == LogKind::File;
            return std::make_tuple((int)w.step, !song, w.kind != LogKind::Playlist, song ? w.from : 0);
        };
        return rank(a) < rank(b);
    };
    std::stable_sort(gain_.begin(), gain_.end(), by_step);
    std::stable_sort(loss_.begin(), loss_.end(), by_step);
    p_.work = std::move(gain_);
    p_.cut = short_;
    if (!short_)
        std::move(loss_.begin(), loss_.end(), std::back_inserter(p_.work));
    return std::move(p_);
}

}

SyncPlan sync_plan(const SyncRule& r, const SyncTable& mine, const SyncTable& theirs, const std::vector<bool>& differ,
                   const SyncAnswers& answers)
{
    return Planner(r, mine, theirs, differ, answers).run();
}

std::vector<uint64_t> sync_list_order(const std::vector<SyncEntry>& rows, const std::vector<uint64_t>& now)
{
    std::vector<ListRowAt> at;
    for (const SyncEntry& r : rows) {
        uint64_t before = 0;
        if (r.state == SyncState::Live && sync_row_before(r.e.item.value, before))
            at.push_back({r.e.key, before, r.e.hlc, r.e.origin});
    }
    return list_row_order(at, now);
}

bool sync_needs_take(const SyncCounts& n, const SyncCounts& done, uint32_t songs, bool first)
{
    uint32_t lost = n.songs_lost(), marks = n.marks_remove, fetched = n.fetched_remove;
    if (first && (lost || marks || fetched || n.marks_replace || n.chosen || n.eq || n.settings))
        return true;
    return (lost && lost + done.songs_lost() > std::min(kTakeSongs, songs / 10)) ||
           (marks && marks + done.marks_remove > kTakeMarks) || (fetched && fetched + done.fetched_remove > kTakeMarks);
}

}
