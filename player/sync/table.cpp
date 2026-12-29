#include "table.h"

#include <algorithm>
#include <cstring>
#include <tuple>

#include "../board/board.h"
#include "../lib/fetchtab.h"
#include "../lib/m3u.h"
#include "../lib/section.h"
#include "../lib/playlists.h"
#include "../lib/taken.h"
#include "../lib/util.h"
#include "../ui/prefs.h"
#include "../web/cardfs.h"

namespace fd {

namespace {

constexpr size_t kBookTimeAt = 43, kCardRefBytes = 8;
constexpr uint16_t kValueKinds = sync_bit(LogKind::Setting) | sync_bit(LogKind::Offset) | sync_bit(LogKind::Pin) |
                                 sync_bit(LogKind::Book) | sync_bit(LogKind::PlRow) | sync_bit(LogKind::History) |
                                 sync_bit(LogKind::ArtBlock);

constexpr uint16_t kListKinds = sync_bit(LogKind::Playlist) | sync_bit(LogKind::PlRow);
constexpr uint8_t kOutKind = 1, kOutKey = 2, kOutList = 3, kOutDir = 4;

struct KindWord {
    const char* word;
    uint16_t kinds;
};
constexpr KindWord kWords[] = {{"lyrics", sync_bit(LogKind::Lyric)},
                               {"offsets", sync_bit(LogKind::Offset)},
                               {"covers", sync_bit(LogKind::Cover)},
                               {"photos", (uint16_t)(sync_bit(LogKind::Artist) | sync_bit(LogKind::Source) |
                                                     sync_bit(LogKind::ArtBlock))},
                               {"pins", sync_bit(LogKind::Pin)},
                               {"places", sync_bit(LogKind::Book)},
                               {"presets", sync_bit(LogKind::Preset)},
                               {"curves", sync_bit(LogKind::EqFile)},
                               {"settings", sync_bit(LogKind::Setting)},
                               {"history", sync_bit(LogKind::History)}};

template <class T> T le(const std::string& s, size_t at)
{
    T v{};
    if (at + sizeof v <= s.size())
        memcpy(&v, s.data() + at, sizeof v);
    return v;
}

bool list_kind(LogKind k) { return k == LogKind::Playlist || k == LogKind::PlRow; }

bool deep(const std::string& path)
{
    return (size_t)std::count(path.begin(), path.end(), '/') >= kSyncDeep;
}

bool hearts_twin(const std::string& name)
{
    static const std::string hearts = sync_twin(kFavoritesFile);
    thread_local std::string last;
    thread_local bool was = false;
    if (name != last) {
        last = name;
        was = sync_twin(name) == hearts;
    }
    return was;
}

bool dotted(const std::string& path)
{
    return path.empty() || path[0] == '.' || path.find("/.") != std::string::npos;
}

bool ends(const std::string& s, const char* e)
{
    size_t n = strlen(e);
    return s.size() >= n && fold_lower(s.substr(s.size() - n)) == e;
}

bool one_name(const std::string& s, size_t from, const char* end)
{
    return s.size() > from + strlen(end) && s.find('/', from) == std::string::npos && !dotted(s) &&
           s.compare(s.size() - strlen(end), strlen(end), end) == 0;
}

bool row_ok(const std::string& value)
{
    std::string row;
    uint32_t n = 0;
    uint64_t before = 0;
    return row_split(value, row, n, before) && row.size() <= kLogNameMax && !area_rel(row) && clean_rel(row) == row &&
           row.find_first_of(std::string("\0\r\n", 3)) == std::string::npos;
}

bool internal(const std::string& name)
{
    return area_rel(name) || (name.find('\n') != std::string::npos && log_rel(name) != name);
}

}

std::string sync_twin(const std::string& path) { return m3u_name_key(card_fold(path)); }

SyncOuts::SyncOuts(const SyncSet& s)
{
    for (const SyncOut& o : s.outs) {
        size_t at = o.what.find(':');
        if (at == std::string::npos)
            continue;
        std::string head = o.what.substr(0, at), tail = o.what.substr(at + 1);
        Word w;
        w.lifted = o.lifted;
        if (head == "kind") {
            w.form = kOutKind;
            w.text = tail;
            for (const KindWord& k : kWords)
                if (tail == k.word)
                    w.kinds = k.kinds;
            if (tail == "songs" || tail == "books")
                w.kinds = sync_bit(LogKind::File);
            if (tail == "playlists" || tail == "hearts" || tail == "dislikes")
                w.kinds = kListKinds;
        } else if (head == "key") {
            w.form = kOutKey;
            w.kinds = sync_bit(LogKind::Setting);
            w.text = tail;
        } else if (head == "list") {
            w.form = kOutList;
            w.kinds = kListKinds;
            w.text = sync_twin(tail);
        } else if (head == "dir") {
            w.form = kOutDir;
            w.kinds = (uint16_t)(kSyncKindsAll & ~(kSyncKindsOwn & ~sync_bit(LogKind::History)));
            w.text = sync_twin(tail) + "/";
        }
        if (w.kinds)
            words_.push_back(std::move(w));
    }
}

bool SyncOuts::out(LogKind kind, const std::string& name, std::string& fold, uint64_t& lifted) const
{
    for (const Word& w : words_) {
        if (!(w.kinds >> (uint8_t)kind & 1))
            continue;
        bool hit = true;
        if (w.form == kOutKind) {
            if (kind == LogKind::File)
                hit = (w.text == "books") == ends(name, ".epub");
            else if (list_kind(kind))
                hit = w.text == (name == kFavoritesFile ? "hearts" : name == kDislikedFile ? "dislikes" : "playlists");
        } else if (w.form == kOutKey) {
            hit = name == w.text;
        } else if (name.find('\n') != std::string::npos) {
            hit = false;
        } else {
            if (fold.empty())
                fold = sync_twin(name);
            hit = w.form == kOutList ? fold == w.text : fold.compare(0, w.text.size(), w.text) == 0;
        }
        if (!hit)
            continue;
        if (!w.lifted)
            return true;
        lifted = std::max(lifted, w.lifted);
    }
    return false;
}

bool sync_name_ok(LogKind kind, const std::string& name)
{
    if (internal(name))
        return false;
    switch (kind) {
    case LogKind::File:
        return !dotted(name) && !deep(name) && log_file_ok(name);
    case LogKind::Playlist:
    case LogKind::PlRow:
        return name == kDislikedFile || name == kFavoritesFile ||
               (!dotted(name) && !deep(name) && ends(name, ".m3u8") && !hearts_twin(name));
    case LogKind::Preset:
        if (ends(name, ".old.ini") || ends(name, ".old.txt"))
            return false;
        return name.compare(0, 11, "eq/graphic/") == 0 ? one_name(name, 11, ".ini")
                                                       : name.compare(0, 3, "eq/") == 0 && one_name(name, 3, ".txt");
    case LogKind::EqFile:
        return name == "eq-headphones.ini" || name == "eq-bluetooth.ini" || name == "eq-graphic-headphones.ini" ||
               name == "eq-graphic-bluetooth.ini";
    case LogKind::Setting:
        return sync_setting(name);
    case LogKind::Book:
        return name.find('\n') != std::string::npos ||
               (board::kReader && !dotted(name) && !deep(name) && ends(name, ".epub") && log_file_ok(name));
    case LogKind::Lyric:
    case LogKind::Offset:
    case LogKind::History:
        return !dotted(name);
    default:
        return !name.empty();
    }
}

size_t sync_group_of(LogKind kind, uint64_t key)
{
    size_t half = kSyncGroups / 2;
    return (size_t)((key ^ (uint64_t)kind * 0x9e3779b97f4a7c15ull) >> 32) % half +
           (kSyncKindsOwn >> (uint8_t)kind & 1 ? half : 0);
}

int64_t sync_book_time(const LogItem& i)
{
    if (i.name.find('\n') != std::string::npos)
        return le<int64_t>(i.value, kBookTimeAt);
    return i.value.size() < 8 ? 0 : le<int64_t>(i.value, i.value.size() - 8);
}

bool sync_row_before(const std::string& value, uint64_t& before)
{
    std::string row;
    uint32_t n = 0;
    return row_split(value, row, n, before);
}

bool SyncTable::shared(SyncAt at, LogEntry& e) const
{
    LogItem& i = e.item;
    if (e.kind == LogKind::History) {
        if (i.value.size() < kCardRefBytes)
            return false;
        i.name = log_rel(i.name);
        i.value.assign(kCardRefBytes, '\0');
    } else if (e.kind == LogKind::PlRow) {
        std::string row;
        uint32_t n = 0;
        uint64_t before = 0;
        if (!row_split(i.value, row, n, before))
            return false;
        auto it = at == SyncAt::Card ? local_->before.find(before) : local_->before.end();
        i.value = row_value(log_rel(row), n, it == local_->before.end() ? before : it->second);
    }
    return log_key(e.kind, i.name, i.value, e.key);
}

int SyncTable::rows(const SyncSource& s)
{
    if (s.at != SyncAt::Card || !(kinds_ >> (uint8_t)LogKind::PlRow & 1))
        return 0;
    local_->before.clear();
    return s.walk(LogKind::PlRow, 0, true, [&](const LogRec& r) {
        LogEntry e;
        std::string row;
        uint32_t n = 0;
        uint64_t before = 0;
        if (r.tomb || !log_parse(r.entry, e) || !row_split(e.item.value, row, n, before))
            return true;
        std::string rel = log_rel(row);
        if (rel != row)
            local_->before[r.key] = row_key(e.item.name, rel, n);
        return true;
    });
}

bool SyncTable::entry(SyncAt at, LogKind kind, const LogRec& r, SyncEntry& x) const
{
    x.at = at;
    x.e.kind = kind;
    x.e.key = r.key;
    x.e.hlc = r.hlc;
    x.e.origin = r.origin;
    x.whole = !r.tomb;
    if (r.tomb) {
        auto it = kind == LogKind::PlRow && at == SyncAt::Card ? local_->before.find(r.key) : local_->before.end();
        if (it != local_->before.end())
            x.e.key = it->second;
        x.state = SyncState::Gone;
        return true;
    }
    if (!log_parse(r.entry, x.e) || !shared(at, x.e))
        return false;
    bool store = sync_fetched_kind(kind) || kind == LogKind::ArtBlock;
    if (!(x.e.item.flags & kLogGone) && !r.here && !store)
        return false;
    x.state = x.e.item.flags & kLogGone ? SyncState::Gone : r.here ? SyncState::Live : SyncState::Off;
    x.bare = bare_ && kind == LogKind::File && x.state == SyncState::Live && (*bare_)[(size_t)at].count(x.e.key);
    return true;
}

bool SyncTable::sends(const SyncEntry& x) const
{
    const SyncItem* i = find(x.e.kind, x.e.key);
    return i && i->at == x.at && i->stamp == x.e.hlc && i->origin == x.e.origin && i->state == x.state;
}

int SyncTable::load(const std::vector<SyncSource>& from)
{
    for (const SyncSource& s : from) {
        if (rows(s) != 0)
            return 0;
        for (uint8_t k = 0; k < kLogKinds; k++) {
            LogKind kind = (LogKind)k;
            if (!(kinds_ >> k & 1) || (kSyncKindsOwn >> k & 1) != (s.at == SyncAt::Own))
                continue;
            int rc = s.walk(kind, 0, true, [&](const LogRec& r) {
                SyncEntry x;
                if (!entry(s.at, kind, r, x))
                    return true;
                if (!add(x) || x.e.key == r.key)
                    return true;
                SyncLocal::Row& l = local_->rows[(size_t)s.at][x.e.key];
                if (!l.key || x.e.hlc > l.stamp)
                    l = {r.key, x.e.hlc};
                return true;
            });
            if (rc != 0)
                return 0;
        }
    }
    seal();
    return why_.empty() ? 1 : 0;
}

bool SyncTable::add(const SyncEntry& x)
{
    const LogEntry& e = x.e;
    if (!(kinds_ >> (uint8_t)e.kind & 1) || x.state == SyncState::None || !why_.empty())
        return false;
    uint64_t lifted = 0, key = 0;
    bool seed = !e.hlc && !e.origin;
    if (!e.key || e.hlc > limit_ || (!seed && (!e.hlc || !e.origin)) ||
        (x.whole && !seed && (e.item.flags & kLogSeed)) ||
        (x.whole && (!log_key(e.kind, e.item.name, e.item.value, key) || key != e.key))) {
        refused_++;
        return false;
    }
    std::string fold;
    if (x.whole && (!sync_name_ok(e.kind, e.item.name) || outs_[0].out(e.kind, e.item.name, fold, lifted) ||
                    outs_[1].out(e.kind, e.item.name, fold, lifted)))
        return false;
    bool card = holder_.set.card && other_.set.card;
    if (x.whole && !card && list_kind(e.kind) && (e.item.name == kFavoritesFile || e.item.name == kDislikedFile))
        return false;
    if (x.whole && e.kind == LogKind::PlRow && limit_ != ~0ull && !row_ok(e.item.value))
        return false;
    if (items_.size() >= kSyncItemsMax || text_ > kSyncTextMax) {
        why_ = "too many items";
        return false;
    }
    SyncItem i;
    i.key = e.key;
    i.stamp = e.hlc;
    i.origin = e.origin;
    i.kind = e.kind;
    i.state = x.state;
    i.at = x.at;
    if (x.whole) {
        i.flags = (uint8_t)(kSyncWhole | (x.bare ? kSyncBare : 0));
        if (e.item.flags & kLogMoved)
            i.flags |= kSyncMoved;
        if (e.prov.by_kind == LogBy::Service)
            i.flags |= e.prov.source == fetch_src_name(FetchSrc::Hand) ? kSyncService | kSyncHand : kSyncService;
        if (kValueKinds >> (uint8_t)e.kind & 1) {
            i.size = e.item.value.size();
            i.crc = crc32(e.item.value.data(), e.item.value.size());
            i.crc += !i.crc;
        } else if (e.kind == LogKind::Artist || e.kind == LogKind::Source) {
            std::string v = std::to_string(e.item.crc) + "\n" + e.item.value;
            i.size = e.item.size;
            i.crc = crc32(v.data(), v.size());
            i.crc += !i.crc;
        } else if (e.kind != LogKind::Playlist) {
            i.size = e.item.size;
            i.crc = e.item.crc;
        }
        i.time = e.kind == LogKind::Book    ? sync_book_time(e.item)
                 : e.kind == LogKind::File  ? e.item.mtime
                 : e.kind == LogKind::PlRow ? (int64_t)row_act(e)
                                            : 0;
        bool live = x.state == SyncState::Live, file = e.kind == LogKind::File, list = e.kind == LogKind::Playlist;
        if (file || list) {
            uint32_t dir = dir_of_file(e.item.name);
            if (!why_.empty())
                return false;
            if (live) {
                if (fold.empty())
                    fold = sync_twin(e.item.name);
                const uint32_t stem = file ? (uint32_t)hash64(fold.substr(0, fold.rfind('.'))) : 0;
                (file ? twins_ : lists_).push_back({hash64(fold), (uint32_t)items_.size(), dir, stem});
                if (file)
                    dirs_[dir].at |= (uint8_t)(1u << (uint8_t)x.at);
                if (file && log_side(e.item.name))
                    i.flags |= kSyncSide;
                if (file && e.item.flags & kLogMoved)
                    moved_[e.key] = e.item.moved;
                if (file && against_ && against_->has_twin(hash64(fold), e.key)) {
                    text_ += e.item.name.size();
                    names_[e.key] = e.item.name;
                }
                for (uint32_t d = dir; d && !dirs_[d].live; d = dirs_[d].up)
                    dirs_[d].live = true;
            } else {
                for (uint32_t d = dir; d; d = dirs_[d].up)
                    dirs_[d].gone = std::max(dirs_[d].gone, e.hlc);
            }
        }
        if (e.kind == LogKind::PlRow)
            row_list_.push_back({e.key, hash64(e.item.name)});
        size_t cut = e.kind == LogKind::Lyric || e.kind == LogKind::Offset || e.kind == LogKind::Pin
                         ? e.item.name.rfind('#')
                         : std::string::npos;
        if (cut != std::string::npos && cut + 1 < e.item.name.size() && e.item.name.find('\n') == std::string::npos &&
            e.item.name.find_first_not_of("0123456789", cut + 1) == std::string::npos)
            songs_.push_back({e.kind, e.key, hash64(e.item.name.substr(0, cut))});
    }
    if (lifted)
        lifts_.push_back({e.kind, e.key, lifted});
    items_.push_back(i);
    return true;
}

uint32_t SyncTable::dir_of_file(const std::string& name)
{
    size_t end = name.rfind('/');
    std::string dir = end == std::string::npos ? "" : name.substr(0, end);
    if (dir.empty() || dir == last_dir_)
        return dir.empty() ? 0 : last_;
    uint32_t up = 0;
    for (size_t a = 0; a < dir.size();) {
        size_t b = std::min(dir.find('/', a), dir.size());
        std::string path = dir.substr(0, b);
        uint64_t exact = hash64(path);
        auto it = dir_at_.find(exact);
        if (it == dir_at_.end()) {
            text_ += b - a;
            if (dirs_.size() >= kSyncDirsMax || text_ > kSyncTextMax) {
                why_ = "too many folders";
                return 0;
            }
            SyncDir d;
            d.leaf = dir.substr(a, b - a);
            d.exact = exact;
            d.fold = hash64(sync_twin(path));
            d.up = up;
            it = dir_at_.emplace(exact, (uint32_t)dirs_.size()).first;
            dirs_.push_back(std::move(d));
        }
        up = it->second;
        a = b + 1;
    }
    last_dir_ = dir;
    last_ = up;
    return up;
}

std::string SyncTable::dir_path(uint32_t dir) const
{
    std::string p;
    for (uint32_t d = dir; d; d = dirs_[d].up)
        p = dirs_[d].leaf + (p.empty() ? "" : "/" + p);
    return p;
}

const SyncDir* SyncTable::dir(uint64_t exact) const
{
    auto it = dir_at_.find(exact);
    return it == dir_at_.end() ? nullptr : &dirs_[it->second];
}

uint64_t SyncTable::list_of(uint64_t row) const
{
    auto it = std::lower_bound(row_list_.begin(), row_list_.end(), std::make_pair(row, (uint64_t)0));
    return it != row_list_.end() && it->first == row ? it->second : 0;
}

uint64_t SyncTable::song_of(LogKind kind, uint64_t key) const
{
    auto it = std::lower_bound(songs_.begin(), songs_.end(), std::make_pair(kind, key), [](const Lift& a, const auto& k) {
        return std::tie(a.kind, a.key) < std::tie(k.first, k.second);
    });
    return it != songs_.end() && it->kind == kind && it->key == key ? it->stamp : key;
}

const std::string* SyncTable::name_of(uint64_t key) const
{
    auto it = names_.find(key);
    return it == names_.end() ? nullptr : &it->second;
}

bool SyncTable::has_twin(uint64_t fold, uint64_t key) const
{
    auto it = std::lower_bound(twins_.begin(), twins_.end(), fold,
                               [](const SyncTwin& a, uint64_t f) { return a.fold < f; });
    for (; it != twins_.end() && it->fold == fold; ++it)
        if (items_[it->item].key != key)
            return true;
    return false;
}

void SyncTable::mark_shared(const std::vector<bool>& differ)
{
    for (SyncDir& d : dirs_)
        d.shared = false;
    for (const SyncTwin& t : twins_)
        if (!differ[sync_group_of(LogKind::File, items_[t.item].key)])
            for (uint32_t d = t.dir; d && !dirs_[d].shared; d = dirs_[d].up)
                dirs_[d].shared = true;
}

uint64_t SyncTable::lift_of(LogKind kind, uint64_t key) const
{
    uint64_t v = 0;
    auto it = std::lower_bound(lifts_.begin(), lifts_.end(), std::make_pair(kind, key), [](const Lift& a, const auto& k) {
        return std::tie(a.kind, a.key) < std::tie(k.first, k.second);
    });
    for (; it != lifts_.end() && it->kind == kind && it->key == key; ++it)
        v = std::max(v, it->stamp);
    return v;
}

void SyncTable::seal()
{
    std::vector<SyncTwin> was = std::move(twins_), lists = std::move(lists_);
    std::vector<uint32_t> order(items_.size());
    for (uint32_t n = 0; n < order.size(); n++)
        order[n] = n;
    auto rank = [](const SyncItem& i) { return i.state == SyncState::Live ? 0 : 1; };
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
        const SyncItem &x = items_[a], &y = items_[b];
        int rx = rank(x), ry = rank(y);
        return std::tie(x.kind, x.key, rx, y.stamp, y.origin, x.at) < std::tie(y.kind, y.key, ry, x.stamp, x.origin, y.at);
    });
    std::vector<SyncItem> out;
    out.reserve(items_.size());
    twins_ = {};
    lists_ = {};
    auto keep = [&](const std::vector<SyncTwin>& from, std::vector<SyncTwin>& to, uint32_t n) {
        auto t = std::lower_bound(from.begin(), from.end(), n, [](const SyncTwin& a, uint32_t v) { return a.item < v; });
        if (t != from.end() && t->item == n)
            to.push_back({t->fold, (uint32_t)out.size(), t->dir, t->stem});
    };
    for (uint32_t n : order) {
        const SyncItem& i = items_[n];
        if (!out.empty() && out.back().kind == i.kind && out.back().key == i.key) {
            bool sure = true;
            if (i.kind != LogKind::File || i.state != SyncState::Live || out.back().state != SyncState::Live ||
                (sync_same(out.back(), i, sure) && sure))
                continue;
            out.push_back(i);
            out.back().flags |= kSyncSecond;
            continue;
        }
        keep(was, twins_, n);
        keep(lists, lists_, n);
        out.push_back(i);
    }
    items_ = std::move(out);
    auto by_fold = [](const SyncTwin& a, const SyncTwin& b) { return std::tie(a.fold, a.item) < std::tie(b.fold, b.item); };
    std::sort(twins_.begin(), twins_.end(), by_fold);
    std::sort(lists_.begin(), lists_.end(), by_fold);
    std::sort(row_list_.begin(), row_list_.end());
    auto by_key = [](const Lift& a, const Lift& b) { return std::tie(a.kind, a.key) < std::tie(b.kind, b.key); };
    std::sort(lifts_.begin(), lifts_.end(), by_key);
    std::sort(songs_.begin(), songs_.end(), by_key);
}

void SyncTable::acts_against(const SyncTable& theirs)
{
    for (SyncItem& i : items_) {
        const SyncItem* o = theirs.find(i.kind, i.key);
        uint64_t lifted = std::max(lift_of(i.kind, i.key), theirs.lift_of(i.kind, i.key));
        const bool both = i.live() && o && o->live();
        bool on = sync_acts(group_, holder_, other_, i, o ? o->at : SyncAt::Own, o != nullptr, both, lifted);
        i.flags = (uint8_t)((i.flags & ~kSyncActs) | (on ? kSyncActs : 0));
    }
}

void SyncTable::sums(SyncSums& out) const
{
    out.fill(0);
    for (const SyncItem& i : items_) {
        if (i.flags & kSyncSecond)
            continue;
        bool gone = i.state == SyncState::Gone;
        uint64_t v[5] = {i.key, i.stamp, i.origin, i.live() || i.state == SyncState::Off ? i.size : 0,
                         (uint64_t)i.kind << 8 | (uint64_t)gone};
        out[sync_group_of(i.kind, i.key)] += hash64(std::string_view((const char*)v, sizeof v));
    }
}

const SyncItem* SyncTable::find(LogKind kind, uint64_t key) const
{
    auto it = std::lower_bound(items_.begin(), items_.end(), std::make_pair(kind, key),
                               [](const SyncItem& a, const auto& k) {
                                   return std::tie(a.kind, a.key) < std::tie(k.first, k.second);
                               });
    return it != items_.end() && it->kind == kind && it->key == key ? &*it : nullptr;
}

uint64_t SyncTable::local(SyncAt at, LogKind kind, uint64_t key) const
{
    if (kind != LogKind::PlRow && kind != LogKind::History)
        return key;
    const auto& m = local_->rows[(size_t)at];
    auto it = m.find(key);
    return it == m.end() ? key : it->second.key;
}

uint64_t SyncTable::moved_from(uint64_t key) const
{
    auto it = moved_.find(key);
    return it == moved_.end() ? 0 : it->second;
}

}
