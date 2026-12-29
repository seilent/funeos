#include "taken.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "index.h"
#include "persist.h"
#include "playlists.h"
#include "tags.h"
#include "util.h"

namespace fd {

namespace {

constexpr uint64_t kNowStamp = UINT64_MAX, kPassing = UINT64_MAX;
constexpr size_t kRowTail = 12;

struct Block {
    size_t first = 0, entry = 0, end = 0;
    uint64_t key = 0;
    bool gone = false;
};

class Keys {
public:
    explicit Keys(const std::string& source) : list_(log_rel(source)) {}
    uint64_t next(const std::string& row) { return row_key(list_, log_rel(row), n_[row]++); }

private:
    std::string list_;
    std::unordered_map<std::string, uint32_t> n_;
};

bool row_file(const std::string& row, std::string& rel, int& cue)
{
    size_t at = row.rfind('#');
    rel = row;
    cue = 0;
    if (at != std::string::npos && at + 1 < row.size() && row.size() - at <= 5 &&
        row.find_first_not_of("0123456789", at + 1) == std::string::npos) {
        rel = row.substr(0, at);
        cue = std::stoi(row.substr(at + 1));
    }
    return !rel.empty() && !area_rel(rel) && rel.find_first_of(std::string("\0\r\n", 3)) == std::string::npos &&
           clean_rel(rel) == rel && track_key(rel, (uint16_t)cue) == row;
}

uint64_t passed(std::unordered_map<uint64_t, uint64_t>& through, uint64_t key)
{
    std::vector<std::unordered_map<uint64_t, uint64_t>::iterator> path;
    auto t = through.find(key);
    for (; t != through.end() && t->second != kPassing; t = through.find(key)) {
        path.push_back(t);
        key = std::exchange(t->second, kPassing);
    }
    if (t != through.end())
        key = 0;
    for (auto& p : path)
        p->second = key;
    return key;
}

void won(LogEntry& e, const RowWon& w)
{
    e.hlc = w.stamp;
    e.origin = w.origin;
    e.clock = w.clock;
    e.prov.by_kind = w.by_kind;
    e.prov.by = w.by;
    e.prov.at = w.at;
    e.item.moved = w.act < w.stamp ? w.act : 0;
}

void line_end(M3u& m)
{
    if (!m.items.empty() && !m.items.back().text.empty() && m.items.back().text.back() != '\n')
        m.items.back().text += m.eol;
}

}

bool row_split(const std::string& value, std::string& row, uint32_t& n, uint64_t& before)
{
    uint16_t len = 0;
    if (value.size() < sizeof len + kRowTail)
        return false;
    memcpy(&len, value.data(), sizeof len);
    if (value.size() != sizeof len + len + kRowTail)
        return false;
    row = value.substr(sizeof len, len);
    memcpy(&n, value.data() + sizeof len + len, sizeof n);
    memcpy(&before, value.data() + sizeof len + len + sizeof n, sizeof before);
    return true;
}

std::vector<uint64_t> list_row_order(const std::vector<ListRowAt>& rows, const std::vector<uint64_t>& now)
{
    auto later = [](const ListRowAt* x, const ListRowAt* y) {
        return std::tie(x->stamp, x->origin, x->key) < std::tie(y->stamp, y->origin, y->key);
    };
    std::unordered_map<uint64_t, bool> placed;
    std::vector<const ListRowAt*> after;
    after.reserve(rows.size());
    for (const ListRowAt& r : rows)
        if (r.key && placed.emplace(r.key, false).second)
            after.push_back(&r);
    std::sort(after.begin(), after.end(), [&later](const ListRowAt* x, const ListRowAt* y) {
        return x->before != y->before ? x->before < y->before : later(x, y);
    });
    std::vector<uint64_t> out, todo{0};
    while (!todo.empty()) {
        uint64_t at = todo.back();
        todo.pop_back();
        if (at) {
            bool& done = placed[at];
            if (done)
                continue;
            done = true;
            out.push_back(at);
        }
        auto it = std::lower_bound(after.begin(), after.end(), at,
                                   [](const ListRowAt* r, uint64_t k) { return r->before < k; });
        for (; it != after.end() && (*it)->before == at; ++it)
            todo.push_back((*it)->key);
    }
    for (uint64_t k : now) {
        auto it = placed.find(k);
        if (it != placed.end() && !it->second) {
            it->second = true;
            out.push_back(k);
        }
    }
    std::vector<const ListRowAt*> left;
    for (const ListRowAt* r : after)
        if (!placed[r->key])
            left.push_back(r);
    std::sort(left.begin(), left.end(), later);
    for (const ListRowAt* r : left)
        out.push_back(r->key);
    return out;
}

ListBuilt list_take(M3u doc, const std::string& dir, const std::string& root, const std::string& source,
                    const std::vector<ListRowIn>& in, const std::vector<RowHad>& had)
{
    ListBuilt out;
    bool area = area_rel(source);
    std::unordered_map<uint64_t, size_t> come, block_of;
    for (size_t i = 0; i < in.size(); i++)
        come.emplace(in[i].key, i);
    std::vector<Block> blocks;
    size_t head = doc.items.size();
    Keys keys(source);
    for (size_t i = 0; i < doc.items.size(); i++) {
        const M3uItem& it = doc.items[i];
        if (!it.entry || it.rel.empty())
            continue;
        uint64_t key = keys.next(track_key(it.rel, it.cue));
        if (!block_of.emplace(key, blocks.size()).second)
            continue;
        size_t first = m3u_unit(doc, i);
        (blocks.empty() ? head : blocks.back().end) = first;
        blocks.push_back({first, i, doc.items.size(), key, false});
    }
    std::vector<ListRowAt> rows;
    std::vector<uint64_t> now;
    std::unordered_map<uint64_t, uint64_t>& through = out.through;
    uint64_t prev = 0;
    for (Block& b : blocks) {
        auto c = come.find(b.key);
        const ListRowIn* r = c == come.end() ? nullptr : &in[c->second];
        if (r && r->gone()) {
            b.gone = true;
            through[b.key] = prev;
            out.removed++;
            continue;
        }
        auto h = std::lower_bound(had.begin(), had.end(), b.key, [](const RowHad& x, uint64_t k) { return x.key < k; });
        bool known = h != had.end() && h->key == b.key;
        rows.push_back(r ? ListRowAt{b.key, r->before, r->stamp, r->origin}
                         : ListRowAt{b.key, prev, known ? h->stamp : kNowStamp - 1, known ? h->origin : 0});
        now.push_back(b.key);
        prev = b.key;
    }
    std::unordered_map<uint64_t, M3uItem> fresh;
    for (const ListRowIn& r : in) {
        if (r.gone() || block_of.count(r.key))
            continue;
        if (r.lost) {
            through[r.key] = r.before;
            out.lost.push_back(r.key);
            continue;
        }
        if (r.even) {
            through[r.key] = r.before;
            out.no.push_back({r.row, "in the other list"});
            out.unfit.push_back(r.key);
            continue;
        }
        std::string rel;
        int cue = 0;
        bool ok = row_file(r.row, rel, cue) && cue <= (int)kChapterCap;
        rel = (area || r.area ? kAreaPrefix : "") + rel;
        if (!ok || m3u_rel(trim(m3u_relative(rel, dir)), dir, root) != rel) {
            through[r.key] = r.before;
            out.no.push_back({r.row, "name not allowed"});
            out.unfit.push_back(r.key);
            continue;
        }
        M3uItem it;
        it.rel = std::move(rel);
        it.cue = (uint16_t)cue;
        fresh.emplace(r.key, std::move(it));
        rows.push_back({r.key, r.before, r.stamp, r.origin});
        out.added++;
    }
    for (auto& t : through)
        (void)passed(through, t.first);
    for (ListRowAt& r : rows)
        r.before = passed(through, r.before);
    std::vector<uint64_t> order = list_row_order(rows, now);
    if (order.size() != rows.size()) {
        fprintf(stderr, "funeos: playlist %s: %zu rows built of %zu, nothing written\n", source.c_str(), order.size(),
                rows.size());
        out.why = "list not built";
        return out;
    }
    out.same = !out.added && !out.removed && order == now;
    if (out.same) {
        out.doc = std::move(doc);
        return out;
    }
    M3u& m = out.doc;
    m.bom = doc.bom;
    m.eol = doc.eol;
    m.items.reserve(doc.items.size() + out.added);
    auto carry = [&](size_t a, size_t b) {
        if (a < b)
            line_end(m);
        for (; a < b; a++)
            m.items.push_back(std::move(doc.items[a]));
    };
    auto put = [&](const Block& b) {
        carry(b.first, b.end);
        for (size_t i = block_of.at(b.key) + 1; i < blocks.size() && blocks[i].gone; i++)
            carry(blocks[i].entry + 1, blocks[i].end);
    };
    carry(0, head);
    for (size_t i = 0; i < blocks.size() && blocks[i].gone; i++)
        carry(blocks[i].entry + 1, blocks[i].end);
    for (uint64_t k : order) {
        auto f = fresh.find(k);
        if (f == fresh.end())
            put(blocks[block_of.at(k)]);
        else
            m3u_insert(m, SIZE_MAX, f->second.rel, dir, f->second.cue);
    }
    if (m3u_size(m) > kListReadMax)
        out.why = "playlist full";
    return out;
}

std::vector<ListRowIn> list_missing(const std::string& source, const std::vector<std::string>& old,
                                    const std::vector<std::string>& now, const std::unordered_set<std::string>& skip)
{
    std::vector<ListRowIn> out;
    std::unordered_set<uint64_t> have;
    Keys keys(source), olds(source);
    for (const std::string& r : now)
        have.insert(keys.next(r));
    uint64_t prev = 0;
    for (const std::string& r : old) {
        uint64_t key = olds.next(r);
        std::string row = log_rel(r);
        if (skip.count(row))
            continue;
        if (have.insert(key).second) {
            ListRowIn x;
            x.key = key;
            x.before = prev;
            x.stamp = kNowStamp;
            x.own = true;
            x.area = area_rel(r);
            x.row = std::move(row);
            out.push_back(std::move(x));
        }
        prev = key;
    }
    return out;
}

bool take_looked(Persist& p, std::shared_ptr<TakeLook>& look, uint32_t rev,
                 std::function<void(TakeLook& look)> work)
{
    if (look && look->rev == rev)
        return look->done;
    look = std::make_shared<TakeLook>();
    look->rev = rev;
    p.call([look, work = std::move(work)] {
        work(*look);
        look->done = true;
    });
    return false;
}

bool mine_later(ChgLog& log, uint64_t scope, LogKind kind, uint64_t key, const RowHad& theirs, bool own, uint64_t seen)
{
    LogRec r;
    return own ? log.find(scope, kind, key, r) && r.hlc > seen
               : mine_later(log, scope, kind, key, theirs.stamp, theirs.origin);
}

void list_later(ChgLog& log, const ListIn& in, TakeLook& look)
{
    auto against = [&](const std::string& row, uint64_t scope, RowWon& mine, uint64_t& act) {
        LogRec o;
        LogEntry e;
        if (!log.find(scope, LogKind::PlRow, row_key(in.other, row, 0), o) || o.tomb || !log_parse(o.entry, e) ||
            (e.item.flags & kLogGone))
            return false;
        act = std::max(act, row_act(e));
        if (std::tie(o.hlc, o.origin) >= std::tie(mine.stamp, mine.origin))
            mine = {o.hlc, o.origin, e.prov.by, e.prov.at, e.clock, e.prov.by_kind, false, 0};
        return true;
    };
    auto pressed = [&](uint64_t scope, uint64_t key, const ListRowIn& r) {
        LogRec o;
        LogEntry e;
        if (!log.find(scope, LogKind::PlRow, key, o) || o.tomb || !log_parse(o.entry, e) ||
            (e.item.flags & kLogGone) || row_act(e) <= r.act)
            return;
        uint64_t& act = look.acts[r.key];
        act = std::max(act, row_act(e));
    };
    uint64_t scope = in.area ? log.area() : log.card();
    bool two = !in.area && log.area();
    for (const ListRowIn& r : in.rows) {
        RowHad theirs{r.key, r.stamp, r.origin};
        if (mine_later(log, scope, LogKind::PlRow, r.key, theirs, r.own, in.seen) ||
            (two && mine_later(log, scope, LogKind::PlRow, row_key(in.list, log_view(r.row), r.n), theirs, r.own,
                               in.seen)))
            look.later.insert(r.key);
        if (!in.primary && !r.gone()) {
            pressed(scope, r.key, r);
            if (two)
                pressed(scope, row_key(in.list, log_view(r.row), r.n), r);
        }
        if (in.other.empty() || r.gone())
            continue;
        RowWon mine;
        uint64_t act = 0;
        bool there = against(r.row, scope, mine, act);
        there = (two && against(log_view(r.row), scope, mine, act)) || there;
        if (!there)
            continue;
        if (r.own || in.primary || r.act > act) {
            look.beaten[r.row] = {std::max(r.act, mine.stamp + 1), r.origin, r.by, r.at, r.clock, r.by_kind, !r.origin,
                                  std::max(r.act, act + 1)};
        } else if (r.act == act) {
            look.even.insert(r.key);
        } else {
            mine.stamp = std::max(act, r.stamp + 1);
            mine.act = act;
            look.lost[r.key] = mine;
        }
    }
}

LogRowsAs list_entries(const std::string& source, const std::vector<std::string>& now, const ListIn& in)
{
    auto come = std::make_shared<std::unordered_map<uint64_t, size_t>>();
    auto shared = std::make_shared<std::unordered_map<uint64_t, uint64_t>>();
    for (size_t i = 0; i < in.rows.size(); i++)
        come->emplace(in.rows[i].key, i);
    std::string list = log_rel(source);
    std::unordered_map<std::string, uint32_t> n;
    for (const std::string& r : now)
        if (std::string rel = log_rel(r); rel != r) {
            uint32_t c = n[r]++;
            (*shared)[row_key(list, r, c)] = row_key(list, rel, c);
        }
    return [come, shared, list, &in](const LogItem& item, LogEntry& e) {
        std::string row;
        uint32_t c = 0;
        uint64_t before = 0;
        if (!row_split(item.value, row, c, before))
            return LogRowAs::Mine;
        auto it = come->find(row_key(list, log_rel(row), c));
        if (it == come->end())
            return LogRowAs::Mine;
        const ListRowIn& r = in.rows[it->second];
        auto s = shared->find(before);
        auto t = in.through.find(r.before);
        bool gone = item.flags & kLogGone;
        uint64_t under = t == in.through.end() ? r.before : t->second;
        const uint64_t kept = in.look && in.look->acts.count(r.key) ? in.look->acts.at(r.key) : 0;
        e.item.moved = std::max(kept, r.act);
        if (r.own || kept || r.gone() != gone || (!gone && (s == shared->end() ? before : s->second) != under))
            return LogRowAs::Changed;
        e.kind = LogKind::PlRow;
        e.item = item;
        e.item.moved = r.act < r.stamp ? r.act : 0;
        e.item.flags = r.flags;
        e.hlc = r.stamp;
        e.origin = r.origin;
        e.clock = r.clock;
        e.prov.by_kind = r.by_kind;
        e.prov.by = r.by;
        e.prov.at = r.at;
        return LogRowAs::Theirs;
    };
}

LogRowsAs list_beaten(std::shared_ptr<const TakeLook> look)
{
    return [look = std::move(look)](const LogItem& item, LogEntry& e) {
        std::string row;
        uint32_t c = 0;
        uint64_t before = 0;
        if (!(item.flags & kLogGone) || !row_split(item.value, row, c, before))
            return LogRowAs::Mine;
        auto it = look->beaten.find(log_rel(row));
        if (it == look->beaten.end() || it->second.own)
            return LogRowAs::Mine;
        e.kind = LogKind::PlRow;
        e.item = item;
        won(e, it->second);
        return LogRowAs::Theirs;
    };
}

LogRowsAs list_moved(ChgLog& log, uint64_t card, const std::string& list, std::shared_ptr<const ListMoved> moved,
                     LogRowsAs as)
{
    return [&log, card, list, moved = std::move(moved), as = std::move(as)](const LogItem& item, LogEntry& e) {
        LogRowAs how = as ? as(item, e) : LogRowAs::Mine;
        std::string row;
        uint32_t c = 0;
        uint64_t before = 0;
        if (how != LogRowAs::Mine || (item.flags & kLogGone) || !row_split(item.value, row, c, before))
            return how;
        auto it = moved->from.find(row);
        for (size_t i = 0; i < moved->from.size() && it != moved->from.end(); i++) {
            LogRec r;
            LogEntry was;
            if (log.find(card, LogKind::PlRow, row_key(list, it->second, c), r) && !r.tomb &&
                log_parse(r.entry, was) && !(was.item.flags & kLogGone)) {
                e.item.moved = row_act(was);
                return LogRowAs::Changed;
            }
            it = moved->from.find(it->second);
        }
        return LogRowAs::Mine;
    };
}

LogEntry row_gone(const std::string& list, const ListRowIn& r, const RowWon& by)
{
    LogEntry e;
    e.kind = LogKind::PlRow;
    e.key = r.key;
    e.item.name = list;
    e.item.value = row_value(r.row, r.n, r.before);
    e.item.flags = kLogGone;
    won(e, by);
    return e;
}

}
