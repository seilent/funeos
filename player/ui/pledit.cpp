#include "pledit.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_set>
#include <utility>

#include "../board/board.h"
#include "../lib/chglog.h"
#include "../lib/hidden.h"
#include "../lib/index.h"
#include "../lib/library.h"
#include "../lib/persist.h"
#include "../lib/taken.h"
#include "../lib/util.h"

namespace fd {

namespace {

bool taken(const std::string& path)
{
    struct stat st;
    return stat(path.c_str(), &st) == 0 || errno != ENOENT;
}

bool playlist_name_ok(const std::string& n)
{
    if (n.empty() || !utf8_valid(n.data(), n.size()) || n.front() == ' ' || n.front() == '.' || n.back() == ' ' ||
        n.back() == '.')
        return false;
    const char* p = n.data();
    const char* end = p + n.size();
    while (p < end) {
        uint32_t c = utf8_next(p, end);
        if (c == 0x1f3f4)
            p += text_flag_tags(p, end);
        else if (text_mark(c) || (c < 0x80 && strchr("/\\:*?\"<>|", (int)c)))
            return false;
    }
    std::string stem = n.substr(0, n.find('.'));
    for (char& c : stem)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul")
        return false;
    return !(stem.size() == 4 && (stem.compare(0, 3, "com") == 0 || stem.compare(0, 3, "lpt") == 0) && stem[3] >= '1' &&
             stem[3] <= '9');
}

}

void list_logged(ListLog& st, std::vector<std::string> rows)
{
    std::lock_guard<std::mutex> l(st.mu);
    if (!st.queued)
        st.rows = std::move(rows);
}

void log_list(Persist* p, ChgLog* log, const std::string& path, const std::string& list, std::shared_ptr<ListLog> st,
              std::vector<std::string> now, bool gone, LogBy by, const std::string& from, uint32_t crc, uint64_t size,
              std::shared_ptr<ListIn> in, std::shared_ptr<TakeLook> beat, std::shared_ptr<const ListMoved> moved)
{
    bool area = area_rel(list);
    uint64_t card = !log ? 0 : area ? log->area() : log->card();
    if (!card || !p || !st) {
        if (in) {
            in->took.held = true;
            in->took.done = true;
        }
        return;
    }
    {
        std::lock_guard<std::mutex> l(st->mu);
        st->queued++;
    }
    p->call(
        path,
        [log, card, area, path, list = log_rel(list), st, now = std::move(now), gone, by, from = log_rel(from), crc,
         size, in, beat, moved]() mutable {
            auto done = [&st, &in, log, area, card](std::vector<std::string>* took) {
                {
                    std::lock_guard<std::mutex> l(st->mu);
                    st->queued--;
                    if (took)
                        st->rows = std::move(*took);
                }
                if (!in)
                    return;
                Took& t = in->took;
                if (took)
                    t.took = in->rows.size() + in->made - in->refused;
                else
                    t.no.push_back({in->list, "not saved"});
                t.held = !took && (area ? log->area() : log->card()) != card;
                if (in->look)
                    in->look->stored = took != nullptr;
                t.done = true;
            };
            struct stat fs;
            std::vector<uint8_t> b;
            if (beat && !beat->stored) {
                done(nullptr);
                return;
            }
            if ((from.empty() && gone && (lstat(path.c_str(), &fs) == 0 || errno != ENOENT)) ||
                (from.empty() && !gone &&
                 (!read_file(path, b, size + 1) || b.size() != size || crc32(b.data(), b.size()) != crc))) {
                done(nullptr);
                return;
            }
            std::vector<uint8_t>().swap(b);
            std::vector<std::string> was, view;
            {
                std::lock_guard<std::mutex> l(st->mu);
                if (from.empty() || gone)
                    was = st->rows;
                else
                    now = st->rows;
            }
            LogProv pv;
            pv.by_kind = by;
            uint64_t key = hash64(list);
            LogRec cur;
            LogEntry e;
            bool live = log->find(card, LogKind::Playlist, key, cur) && !cur.tomb && log_parse(cur.entry, e) &&
                        !(e.item.flags & kLogGone);
            bool ok = true;
            if (gone == live || !from.empty()) {
                LogItem it;
                it.name = list;
                it.flags = (uint8_t)((gone ? kLogGone : 0) | (from.empty() ? 0 : kLogMoved));
                it.moved = from.empty() ? 0 : hash64(from);
                LogPut r = in && in->made && !in->own ? log->apply(card, log_bytes(in->entry))
                                                      : log->change(card, LogKind::Playlist, key, it, pv);
                ok = r == LogPut::Stored || r == LogPut::Older;
            }
            if (area) {
                view = now;
                for (std::vector<std::string>* v : {&was, &view})
                    for (std::string& r : *v)
                        r = log_rel(r);
            }
            const std::vector<std::string>& to = area ? view : now;
            LogRowsAs as = in ? list_entries(list, to, *in) : beat ? list_beaten(beat) : LogRowsAs();
            if (moved)
                as = list_moved(*log, card, list, moved, std::move(as));
            ok = log->rows(card, list, was, to, pv, as) && ok;
            for (size_t i = 0; in && i < in->rows.size(); i++) {
                const ListRowIn& r = in->rows[i];
                if (!r.lost)
                    continue;
                LogPut put = log->apply(card, log_bytes(row_gone(list, r, in->look->lost.at(r.key))));
                ok = ok && (put == LogPut::Stored || put == LogPut::Older);
            }
            done(ok && from.empty() ? &now : nullptr);
        },
        [st, in] {
            {
                std::lock_guard<std::mutex> l(st->mu);
                st->queued--;
            }
            if (!in)
                return;
            in->took.held = true;
            in->took.done = true;
        },
        false);
}

void list_finds(Persist* p, ChgLog* log, const std::string& path, const std::string& list, std::shared_ptr<ListLog> st,
                const std::string& bare)
{
    p->call(
        path,
        [log, list, st, bare] {
            uint64_t card = log->card();
            if (!log->findable(card))
                return;
            std::vector<std::string> rows;
            {
                std::lock_guard<std::mutex> l(st->mu);
                if (st->queued)
                    return;
                rows = st->rows;
            }
            std::unordered_set<uint64_t> left;
            bool read = log->scan(card, LogKind::PlRow, [&](const LogRec& r) {
                LogEntry e;
                if (!r.tomb && log_parse(r.entry, e) && !(e.item.flags & kLogGone) && e.item.name == list)
                    left.insert(r.key);
                return true;
            });
            LogRec cur;
            uint64_t key = hash64(list);
            bool known = log->find(card, LogKind::Playlist, key, cur);
            if (!read || (!known && rows.empty()))
                return;
            bool ok = true;
            auto note = [&ok](LogPut r) { ok = ok && (r == LogPut::Stored || r == LogPut::Older); };
            std::unordered_map<std::string, uint32_t> n;
            uint64_t prev = 0;
            LogItem it;
            it.name = list;
            for (const std::string& row : rows) {
                uint32_t c = n[row]++;
                uint64_t k = row_key(list, row, c);
                it.value = row_value(row, c, prev);
                prev = k;
                it.flags = known ? kLogFound : kLogSeed;
                note(left.erase(k) ? log->found(card, LogKind::PlRow, k, it, {})
                                   : log->change(card, LogKind::PlRow, k, it, {}));
            }
            it.value.clear();
            it.flags = kLogGone;
            if (!bare.empty() && left.empty() && unlink(bare.c_str()) == 0)
                fsync_dir(dir_of(bare));
            if (!bare.empty())
                left.clear();
            for (uint64_t k : left)
                note(log->found(card, LogKind::PlRow, k, it, {}));
            it.flags = kLogSeed;
            if (ok && !known)
                note(log->change(card, LogKind::Playlist, key, it, {}));
            if (!ok)
                fprintf(stderr, "funeos: playlist %s not entered in the change log\n", list.c_str());
        },
        {}, false);
}

size_t list_add_bytes(const ListDoc& d, const Snapshot& s, const std::vector<uint32_t>& tracks, bool top, bool unique)
{
    std::unordered_set<uint32_t> have;
    if (unique)
        have.insert(d.list.tracks.begin(), d.list.tracks.end());
    PathRec rec;
    size_t n = 0, bytes = 0, eol = d.doc.eol.size();
    for (uint32_t t : tracks) {
        if (t >= s.tracks() || (unique && !have.insert(t).second) || !s.path(t, rec))
            continue;
        int cue = track_sub(s.track(t));
        bytes += (cue ? strlen(kCueDirective) + std::to_string(cue).size() + eol : 0) + d.row_bytes(rec) + eol;
        n++;
    }
    if (!n)
        return 0;
    bool entries = std::any_of(d.doc.items.begin(), d.doc.items.end(), [](const M3uItem& it) { return it.entry; });
    if (d.doc.items.empty() && d.doc.bom.empty())
        bytes += strlen("#EXTM3U") + d.doc.eol.size();
    else if ((!top || !entries) && !d.doc.items.empty() && !d.doc.items.back().text.empty() &&
             d.doc.items.back().text.back() != '\n')
        bytes += d.doc.eol.size();
    return bytes;
}

void ListWaits::set_card(const std::string& id, uint32_t gen)
{
    card_ = id;
    gen_ = gen;
    carded_ = true;
}

void ListWaits::clear()
{
    waits_.erase(std::remove_if(waits_.begin(), waits_.end(), [](const ListWait& w) { return !area_rel(w.source); }),
                 waits_.end());
    for (auto it = failed_.begin(); it != failed_.end();)
        it = area_rel(*it) ? std::next(it) : failed_.erase(it);
    card_.clear();
    gen_ = 0;
    carded_ = false;
    lost_ = ListLoss::None;
}

void ListWaits::add(uint64_t seq, const std::string& source, std::shared_ptr<ListWait::Errno> drop)
{
    ListWait w;
    w.seq = seq;
    w.source = source;
    w.card = card_;
    w.gen = gen_;
    w.carded = carded_;
    w.drop = std::move(drop);
    waits_.push_back(std::move(w));
}

bool ListWaits::wake(bool drain) const
{
    return !waits_.empty() ||
           std::any_of(failed_.begin(), failed_.end(), [drain](const std::string& s) { return drain || area_rel(s); });
}

bool ListWaits::waiting(const std::string& source) const
{
    return std::any_of(waits_.begin(), waits_.end(), [&source](const ListWait& w) { return w.source == source; });
}

void ListWaits::rekey(const std::string& from, const std::string& to)
{
    for (ListWait& w : waits_)
        if (w.source == from)
            w.source = to;
    if (failed_.erase(from))
        failed_.insert(to);
}

std::vector<std::string> ListWaits::poll(Persist* p, const std::string& card, uint32_t gen, bool holding, bool ready,
                                         bool area)
{
    std::vector<std::string> out;
    if (!pending())
        return out;
    bool lost = holding;
    for (ListWait& w : waits_) {
        if (area_rel(w.source))
            continue;
        if (!w.carded) {
            w.card = card;
            w.gen = gen;
            w.carded = true;
        }
        lost = lost || w.card != card || w.gen != gen;
    }
    if (lost)
        for (const ListWait& w : waits_)
            if (!area_rel(w.source))
                failed_.insert(w.source);
    if (p && !waits_.empty()) {
        uint64_t low = p->done_below();
        if (hook_)
            hook_();
        std::vector<uint64_t> seqs;
        for (const ListWait& w : waits_)
            seqs.push_back(w.seq);
        std::vector<uint64_t> bad = p->take_failed(seqs);
        for (auto it = waits_.begin(); it != waits_.end();) {
            bool fail = std::find(bad.begin(), bad.end(), it->seq) != bad.end();
            if (!fail && it->seq >= low) {
                ++it;
                continue;
            }
            if (!fail && it->drop) {
                std::lock_guard<std::mutex> l(it->drop->mu);
                fail = it->drop->err != 0;
            }
            if (fail) {
                failed_.insert(it->source);
                lost_ = it->drop ? ListLoss::Delete : ListLoss::Save;
                lost_area_ = area_rel(it->source);
            }
            it = waits_.erase(it);
        }
    }
    for (auto it = failed_.begin(); it != failed_.end();) {
        const std::string& src = *it;
        if (!(area_rel(src) ? area : ready) || waiting(src)) {
            ++it;
            continue;
        }
        out.push_back(src);
        it = failed_.erase(it);
    }
    return out;
}

void PlaylistEdits::attach(Persist* p, const std::string& root, const std::string& data_dir)
{
    persist_ = p;
    root_ = root;
    data_ = data_dir;
}

std::string PlaylistEdits::root_of(const std::string& source) const
{
    return area_rel(source) ? board::kUserArea : root_;
}

std::string PlaylistEdits::file_of(const std::string& source) const
{
    return media_path(root_, board::kUserArea, source);
}

bool PlaylistEdits::area() const { return *board::kUserArea && snap_ && area_rel(snap_->prefix()); }

std::string PlaylistEdits::order_root() const { return area() ? board::kUserArea : root_; }

std::string PlaylistEdits::order_key() const { return (area() ? kAreaPrefix : "") + std::string(kListOrderFile); }

bool PlaylistEdits::here(const Move& m) const { return m.card == card_ || area_rel(m.to); }

void PlaylistEdits::attach_card(const std::string& dir)
{
    data_ = dir;
    leave();
}

void PlaylistEdits::leave()
{
    drop_order();
    for (auto it = edits_.begin(); it != edits_.end();)
        it = area_rel(it->second.d.list.source) ? std::next(it) : edits_.erase(it);
    waits_.clear();
    card_++;
    rev_++;
}

void PlaylistEdits::set_library(std::shared_ptr<const Snapshot> s, std::vector<std::string> not_read,
                                std::shared_ptr<const KeyTable> keys)
{
    if (area() != (*board::kUserArea && s && area_rel(s->prefix()))) {
        drop_order();
        rev_++;
    }
    snap_ = std::move(s);
    keys_ = keys && keys->of(snap_) ? std::move(keys) : nullptr;
    not_read_ = std::move(not_read);
    PathRec rec;
    area_in_ = area() || (*board::kUserArea && snap_ && snap_->tracks() && snap_->path(snap_->tracks() - 1, rec) &&
                          area_rel(rec.path));
    if (!edits_.empty())
        rev_++;
    leave_taken(nullptr);
    for (auto& e : edits_)
        if (!e.second.gone)
            e.second.d.resolve(snap_.get(), data_, not_read_, keys_.get());
}

void PlaylistEdits::leave_taken(const PlaylistSet* scanned)
{
    for (auto it = edits_.begin(); it != edits_.end();) {
        Edit& e = it->second;
        const Playlist& l = e.d.list;
        bool out = false;
        if (e.taken && !e.gone && !saving(l.source))
            out = scanned ? std::any_of(scanned->lists.begin(), scanned->lists.end(),
                                        [&l](const Playlist& p) {
                                            return p.source == l.source && p.tracks == l.tracks &&
                                                   p.skipped == l.skipped;
                                        })
                          : e.taken++ > 1;
        it = out ? edits_.erase(it) : std::next(it);
    }
}

void PlaylistEdits::reread()
{
    if (edits_.empty())
        return;
    for (auto it = edits_.begin(); it != edits_.end();) {
        bool moving = it->second.moving || renaming(it->first);
        reread_owed_ = reread_owed_ || moving;
        it = moving || fill(it->second) ? std::next(it) : edits_.erase(it);
    }
    rev_++;
}

std::shared_ptr<const PlaylistSet> PlaylistEdits::merge(const std::shared_ptr<const PlaylistSet>& scanned)
{
    if (scanned && scanned->scanned && snap_ && scanned->stamp == snap_->head().paths_stamp)
        leave_taken(scanned.get());
    if (edits_.empty() && !ordered_)
        return scanned;
    auto out = std::make_shared<PlaylistSet>();
    out->stamp = scanned ? scanned->stamp : snap_ ? snap_->head().paths_stamp : 0;
    out->scanned = scanned && scanned->scanned;
    if (scanned) {
        for (const Playlist& p : scanned->lists)
            if (edits_.find(m3u_fold(p.source)) == edits_.end())
                out->lists.push_back(p);
        for (const UnreadList& u : scanned->unread)
            if (edits_.find(m3u_fold(u.source)) == edits_.end())
                out->unread.push_back(u);
    }
    for (const auto& e : edits_)
        if (!e.second.gone && (area_in_ || !area_rel(e.second.d.list.source)))
            out->lists.push_back(e.second.d.list);
    place_lists(*out, ordered_ ? order_ : scanned ? scanned->order : std::vector<std::string>{});
    return out;
}

bool PlaylistEdits::find_order()
{
    if (ordered_)
        return true;
    order_.clear();
    if (waits_.waiting(order_key()))
        return false;
    int got = 0;
    order_ = read_list_order(order_root(), nullptr, &got);
    return got >= 0;
}

void PlaylistEdits::drop_order()
{
    if (ordered_ && area() &&
        std::any_of(moves_.begin(), moves_.end(), [](const Move& m) { return area_rel(m.to); }))
        save_order();
    order_.clear();
    ordered_ = false;
}

void PlaylistEdits::own_order(const PlaylistSet& shown)
{
    ordered_ = true;
    std::unordered_set<std::string> have;
    for (const std::string& source : order_)
        have.insert(m3u_fold(source));
    size_t i = 0, k = 0;
    while (i < shown.lists.size() || k < shown.unread.size()) {
        bool list = k == shown.unread.size() ||
                    (i < shown.lists.size() && list_before(shown.lists[i], shown.unread[k]));
        const std::string& source = list ? shown.lists[i++].source : shown.unread[k++].source;
        if (have.insert(m3u_fold(source)).second)
            order_.push_back(source);
    }
}

void PlaylistEdits::order_name(const std::string& from, const std::string& to)
{
    std::string f = m3u_fold(from), t = m3u_fold(to);
    auto at = std::find_if(order_.begin(), order_.end(), [&f](const std::string& s) { return m3u_fold(s) == f; });
    if (at == order_.end())
        return;
    *at = to;
    size_t keep = (size_t)(at - order_.begin());
    for (size_t i = order_.size(); i-- > 0;)
        if (i != keep && m3u_fold(order_[i]) == t)
            order_.erase(order_.begin() + (long)i);
}

void PlaylistEdits::save_order()
{
    rev_++;
    if (persist_)
        waits_.add(persist_->write(order_root() + "/" + kListOrderFile, list_order_bytes(order_), "", 0644,
                                   WriteForm::Synced),
                   order_key());
}

int PlaylistEdits::shift(const PlaylistSet& shown, const std::string& source, int d)
{
    bool had = ordered_;
    if (!find_order())
        return -1;
    own_order(shown);
    std::unordered_set<std::string> rows;
    for (const Playlist& p : shown.lists)
        rows.insert(m3u_fold(p.source));
    for (const UnreadList& u : shown.unread)
        rows.insert(m3u_fold(u.source));
    std::vector<size_t> at;
    size_t me = SIZE_MAX;
    for (size_t i = 0; i < order_.size(); i++) {
        std::string k = m3u_fold(order_[i]);
        if (!rows.erase(k))
            continue;
        if (k == m3u_fold(source))
            me = at.size();
        at.push_back(i);
    }
    if (me == SIZE_MAX || (d < 0 ? me == 0 : me + 1 >= at.size())) {
        if (!had)
            rev_++;
        return 0;
    }
    std::swap(order_[at[me]], order_[at[d < 0 ? me - 1 : me + 1]]);
    save_order();
    return 1;
}

void PlaylistEdits::init(Edit& e, const std::string& source) const
{
    e.d.set_gap(gap_);
    e.d.dir = source.find('/') == std::string::npos ? "" : dir_of(source);
    e.d.expand = true;
    e.d.list.source = source;
    std::string base = base_of(source);
    e.d.list.name = base.substr(0, base.rfind('.'));
}

bool PlaylistEdits::fill(Edit& e)
{
    const std::string& source = e.d.list.source;
    std::vector<uint8_t> raw;
    int status = read_or_tmp(file_of(source), raw, kListReadMax);
    if (status < 0) {
        fprintf(stderr, "funeos: playlist %s: %s\n", source.c_str(), strerror(-status));
        return false;
    }
    e.gone = status == 0;
    e.adopted = status == 2;
    e.crc = crc32(raw.data(), raw.size());
    e.d.doc = status > 0 ? m3u_parse(raw, e.d.dir, root_of(source)) : M3u{};
    e.d.resolve(snap_.get(), data_, not_read_, keys_.get());
    list_logged(*e.logged, m3u_rows(e.d.doc));
    return true;
}

PlaylistEdits::Edit* PlaylistEdits::load(const std::string& source)
{
    auto it = edits_.find(m3u_fold(source));
    if (it != edits_.end())
        return it->second.gone ? nullptr : &it->second;
    if (!writable_list(source))
        return nullptr;
    Edit e;
    init(e, source);
    if (!fill(e))
        return nullptr;
    if (e.gone) {
        fprintf(stderr, "funeos: playlist %s: missing\n", source.c_str());
        return nullptr;
    }
    return &(edits_[m3u_fold(source)] = std::move(e));
}

uint64_t PlaylistEdits::save(Edit& e, LogBy by, const std::shared_ptr<ListIn>& in, bool same)
{
    rev_++;
    e.by = by;
    if (!in)
        e.taken = 0;
    if (e.moving)
        e.dirty = true;
    if (!persist_ || e.moving)
        return 0;
    std::string file = file_of(e.d.list.source);
    std::vector<uint8_t> bytes = m3u_bytes(e.d.doc);
    uint32_t crc = crc32(bytes.data(), bytes.size());
    uint64_t size = bytes.size();
    uint64_t seq = 0;
    if (!same || e.adopted) {
        seq = persist_->write(file, std::move(bytes), e.adopted ? file + ".new" : "", 0644, WriteForm::Synced);
        waits_.add(seq, m3u_fold(e.d.list.source));
    }
    std::vector<std::string> rows = m3u_rows(e.d.doc);
    log_list(persist_, log_, file, e.d.list.source, e.logged, std::move(rows), false, by, "", crc, size, in);
    if (e.adopted) {
        persist_->remove(file + ".tmp", file);
        persist_->remove(file + ".new", file);
        e.adopted = false;
    }
    return seq;
}

const Playlist* PlaylistEdits::list(const std::string& source)
{
    Edit* e = load(source);
    return e ? &e->d.list : nullptr;
}

size_t PlaylistEdits::bytes(const std::string& source)
{
    Edit* e = load(source);
    return e ? m3u_size(e->d.doc) : 0;
}

size_t PlaylistEdits::add_bytes(const std::string& source, const std::vector<uint32_t>& tracks)
{
    if (!snap_)
        return 0;
    if (source.empty()) {
        ListDoc d;
        d.set_gap(gap_);
        d.dir = dir_of(kFavoritesFile);
        return list_add_bytes(d, *snap_, tracks, false, false);
    }
    Edit* e = load(source);
    return e ? list_add_bytes(e->d, *snap_, tracks, false, false) : 0;
}

bool PlaylistEdits::internal(const std::vector<uint32_t>& tracks) const
{
    PathRec rec;
    return *board::kUserArea && std::all_of(tracks.begin(), tracks.end(), [&](uint32_t t) {
        return snap_ && t < snap_->tracks() && snap_->path(t, rec) && area_rel(rec.path);
    });
}

int PlaylistEdits::add(const std::string& source, const std::vector<uint32_t>& tracks, LogBy by)
{
    Edit* e = snap_ ? load(source) : nullptr;
    if (!e)
        return -1;
    int n = e->d.add(*snap_, tracks, false, false);
    if (n)
        save(*e, by);
    return n;
}

int PlaylistEdits::create(const PlaylistSet* shown, const std::vector<uint32_t>& tracks, std::string& name, LogBy by)
{
    if (!snap_)
        return -1;
    PathRec rec;
    if (!tracks.empty() && std::none_of(tracks.begin(), tracks.end(),
                                        [&](uint32_t t) { return t < snap_->tracks() && snap_->path(t, rec); }))
        return -1;
    std::string dir = (area() ? kAreaPrefix : "") + dir_of(kFavoritesFile);
    for (int n = 1; n < 10000; n++) {
        std::string nm = "playlist " + std::to_string(n), source = dir + "/" + nm + ".m3u8";
        auto it = edits_.find(m3u_fold(source));
        bool used = (it != edits_.end() && !it->second.gone) || waits_.waiting(m3u_fold(source));
        for (const Move& m : moves_)
            used = used || (here(m) && (m3u_fold(m.from) == m3u_fold(source) || m3u_fold(m.to) == m3u_fold(source)));
        if (shown)
            for (const Playlist& p : shown->lists)
                used = used || m3u_fold(p.source) == m3u_fold(source) || m3u_fold(p.name) == m3u_fold(nm);
        if (shown)
            for (const UnreadList& u : shown->unread)
                used = used || m3u_fold(u.source) == m3u_fold(source) || m3u_fold(u.name) == m3u_fold(nm);
        if (used || taken(file_of(source)) || taken(file_of(source) + ".tmp"))
            continue;
        Edit e;
        e.d.set_gap(gap_);
        e.d.dir = dir;
        e.d.list.name = nm;
        e.d.list.source = source;
        int added = 0;
        if (tracks.empty())
            e.d.doc.items.push_back({"#EXTM3U" + e.d.doc.eol, "", false, 0xFFFFFFFFu});
        else if ((added = e.d.add(*snap_, tracks, false, false)) <= 0)
            return -1;
        name = nm;
        save(edits_[m3u_fold(source)] = std::move(e), by);
        if (shown && find_order() && !order_.empty()) {
            own_order(*shown);
            order_.erase(std::remove_if(order_.begin(), order_.end(),
                                        [&](const std::string& s) { return m3u_fold(s) == m3u_fold(source); }),
                         order_.end());
            order_.push_back(source);
            save_order();
        }
        return added;
    }
    return -2;
}

long PlaylistEdits::remove_row(const std::string& source, size_t row, uint32_t track, LogBy by)
{
    Edit* e = load(source);
    long r = e ? e->d.remove_row(row, track) : -1;
    if (r < 0)
        return r;
    save(*e, by);
    return r;
}

long PlaylistEdits::move_row(const std::string& source, size_t row, uint32_t track, int d, LogBy by)
{
    Edit* e = load(source);
    long to = e ? e->d.move_row(row, track, d) : -1;
    if (to < 0)
        return to;
    save(*e, by);
    return to;
}

long PlaylistEdits::move_to(const std::string& source, size_t row, uint32_t track, size_t to, LogBy by)
{
    Edit* e = load(source);
    long at = e ? e->d.move_to(row, track, to) : -1;
    if (at < 0)
        return at;
    save(*e, by);
    return at;
}

bool PlaylistEdits::drop(const std::string& source, LogBy by, bool unlink_file)
{
    if (!writable_list(source))
        return false;
    Edit& e = edits_[m3u_fold(source)];
    if (e.d.list.source.empty())
        init(e, source);
    e.gone = true;
    e.by = by;
    e.d.doc = M3u{};
    e.d.index();
    rev_++;
    if (!e.moving && unlink_file)
        unlink(e);
    if (!e.moving) {
        log_list(persist_, log_, file_of(source), e.d.list.source, e.logged, {}, true, by);
    }
    return true;
}

bool PlaylistEdits::saving(const std::string& source) const
{
    const std::string key = m3u_fold(source);
    auto it = edits_.find(key);
    if (renaming(source) || waits_.waiting(key))
        return true;
    if (it == edits_.end())
        return false;
    const Edit& e = it->second;
    std::lock_guard<std::mutex> l(e.logged->mu);
    return e.dirty || e.moving || e.logged->queued;
}

bool PlaylistEdits::there(const std::string& source) const { return taken(file_of(source)); }

ListTook PlaylistEdits::take_rows(const std::shared_ptr<ListIn>& in, std::string& why)
{
    std::string source = (in->area ? kAreaPrefix : "") + in->list, key = m3u_fold(source);
    auto at = edits_.find(key);
    bool held = at != edits_.end();
    if (renaming(source) || (held && (at->second.moving || (at->second.gone && waits_.waiting(key)))))
        return ListTook::Later;
    auto no = [&why](const char* text) {
        why = text;
        return ListTook::No;
    };
    if (!persist_ || !log_)
        return no("not written");
    if (!writable_list(source))
        return no("not allowed");
    if (!take_looked(*persist_, in->look, rev_, [log = log_, in](TakeLook& l) { list_later(*log, *in, l); }))
        return ListTook::Later;
    if (!in->look->later.empty())
        return no("changed");
    if (m3u_in_radio(in->list)) {
        std::vector<uint8_t> raw;
        int got = read_or_tmp(file_of(source), raw, kListReadMax);
        if (got < 0 || m3u_stations(in->list, raw))
            return no(got < 0 ? "not readable" : "not allowed");
    }
    bool there = taken(file_of(source));
    Edit* e = held || there ? load(source) : nullptr;
    if (!e && (there || !in->made))
        return no(there ? "not readable" : "no such list");
    std::string base = base_of(source);
    if (e ? e->d.list.source != source : !playlist_name_ok(base.substr(0, base.rfind('.'))))
        return no("name not allowed");
    Edit made;
    if (!e) {
        init(made, source);
        made.d.doc.items.push_back({"#EXTM3U" + made.d.doc.eol, "", false, 0xFFFFFFFFu});
    }
    const ListDoc& d = e ? e->d : made.d;
    ListBuilt b = list_take(d.doc, d.dir, root_of(source), source, in->rows, in->had);
    if (b.why)
        return no(b.why);
    bool same = e && b.same;
    if (!e) {
        made.taken = 1;
        e = &(edits_[key] = std::move(made));
    }
    if (!held || e->taken)
        e->taken = 1;
    e->d.doc = std::move(b.doc);
    e->d.resolve(snap_.get(), data_, not_read_, keys_.get());
    in->through = std::move(b.through);
    in->refused = b.no.size();
    in->took.no = std::move(b.no);
    in->took.unfit = std::move(b.unfit);
    save(*e, LogBy::Unit, in, same);
    return ListTook::Yes;
}

void PlaylistEdits::forget(const std::string& source)
{
    auto it = edits_.find(m3u_fold(source));
    if (it == edits_.end() || it->second.moving || renaming(it->first) ||
        (it->second.gone && access(file_of(it->second.d.list.source).c_str(), F_OK) != 0))
        return;
    edits_.erase(it);
    rev_++;
}

uint32_t PlaylistEdits::relink(const std::vector<M3uMove>& moved, bool fold, LogBy by, uint32_t& refused,
                               const std::map<std::string, uint32_t>& wrote)
{
    uint32_t n = 0;
    M3uRoute route(moved, fold,
                   [this](const std::string& rel) { return m3u_there(media_path(root_, board::kUserArea, rel)); });
    std::vector<std::string> order = ordered_ ? order_ : read_list_order(order_root());
    bool gone = false;
    for (std::string& source : order)
        gone = route.go(source) || gone;
    if (gone) {
        order_ = std::move(order);
        ordered_ = true;
        save_order();
    }
    for (auto& e : edits_) {
        auto w = wrote.find(e.first);
        M3u doc = e.second.d.doc;
        for (M3uItem& it : e.second.d.doc.items)
            if (area_rel(it.rel) == route.area())
                it.at = 0;
        if (e.second.gone || (w != wrote.end() && w->second == e.second.crc) ||
            !m3u_relink(doc, e.second.d.dir, route, route.after(e.second.d.list.source)))
            continue;
        if (m3u_size(doc) > kListReadMax) {
            fprintf(stderr, "funeos: playlist %s not relinked: %s\n", e.second.d.list.source.c_str(), strerror(EFBIG));
            refused++;
            continue;
        }
        e.second.d.take(std::move(doc));
        e.second.d.resolve(snap_.get(), data_, not_read_, keys_.get());
        save(e.second, by);
        n++;
    }
    return n;
}

std::vector<std::string> PlaylistEdits::held() const
{
    std::vector<std::string> out;
    for (const auto& e : edits_)
        out.push_back(e.first);
    return out;
}

void PlaylistEdits::unlink(const Edit& e)
{
    if (!persist_)
        return;
    std::string file = file_of(e.d.list.source);
    auto rec = std::make_shared<ListWait::Errno>();
    uint64_t seq = persist_->call(file, [rec, file] {
        int err = 0;
        for (const std::string& f : {file + ".tmp", file})
            if (!err && ::unlink(f.c_str()) != 0 && errno != ENOENT)
                err = errno;
        if (!err)
            fsync_dir(dir_of(file));
        std::lock_guard<std::mutex> l(rec->mu);
        rec->err = err;
    }, {});
    waits_.add(seq, m3u_fold(e.d.list.source), rec);
}

void PlaylistEdits::settle(Edit& e)
{
    bool dirty = std::exchange(e.dirty, false);
    if (e.gone) {
        unlink(e);
        log_list(persist_, log_, file_of(e.d.list.source), e.d.list.source, e.logged, {}, true, e.by);
    } else if (dirty) {
        save(e, e.by);
    }
}

std::string PlaylistEdits::rename_refusal(const PlaylistSet* shown, const std::string& source,
                                          const std::string& name) const
{
    std::string base = base_of(source), ext = base.substr(base.rfind('.')), dir = dir_of(file_of(source));
    if (name == base.substr(0, base.rfind('.')))
        return "";
    if (!playlist_name_ok(name))
        return "name not allowed";
    if (shown) {
        for (const Playlist& p : shown->lists)
            if (m3u_fold(p.source) != m3u_fold(source) && m3u_fold(p.name) == m3u_fold(name))
                return "name taken";
        for (const UnreadList& u : shown->unread)
            if (m3u_fold(u.name) == m3u_fold(name))
                return "name taken";
    }
    size_t top = area_rel(source) ? kAreaPrefixLen : 0;
    if (m3u_fold(source.substr(top, source.size() - base.size() - top)) == m3u_fold(dir_of(kFavoritesFile) + "/") &&
        m3u_fold(name + ext) == m3u_fold(base_of(kFavoritesFile)))
        return "name taken";
    int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    bool taken = fd >= 0 && list_taken(fd, base, name + ext);
    if (fd >= 0)
        ::close(fd);
    return taken ? "name taken" : "";
}

int PlaylistEdits::rename(const PlaylistSet* shown, const std::string& source, const std::string& name,
                          std::function<bool()> card, std::string& to, LogBy by)
{
    Edit* e = persist_ ? load(source) : nullptr;
    if (!e || e->moving)
        return -1;
    std::string from = e->d.list.source, base = base_of(from);
    to = from.substr(0, from.size() - base.size()) + name + base.substr(base.rfind('.'));
    Edit moved = std::move(*e);
    Move m{0, card_, from, to, moved.d.list.name, moved.adopted, by};
    moved.adopted = false;
    moved.d.list.source = to;
    moved.d.list.name = name;
    bool area = area_rel(from);
    size_t top = area ? kAreaPrefixLen : 0;
    if (area)
        card = [] { return true; };
    m.seq = moved.moving = persist_->move_list(root_of(from), from.substr(top), to.substr(top), std::move(card));
    std::string fk = m3u_fold(from), tk = m3u_fold(to);
    if (fk != tk) {
        Edit& tomb = edits_[fk] = Edit{};
        init(tomb, from);
        tomb.gone = true;
    }
    edits_[tk] = std::move(moved);
    moves_.push_back(std::move(m));
    if (shown && find_order() && !order_.empty())
        own_order(*shown);
    order_name(from, to);
    rev_++;
    return 1;
}

std::vector<std::string> PlaylistEdits::moving() const
{
    std::vector<std::string> out;
    for (const Move& m : moves_)
        if (here(m)) {
            out.push_back(m.from);
            out.push_back(m.to);
        }
    return out;
}

bool PlaylistEdits::renaming(const std::string& source) const
{
    std::string k = m3u_fold(source);
    return std::any_of(moves_.begin(), moves_.end(), [&](const Move& m) {
        return here(m) && (m3u_fold(m.from) == k || m3u_fold(m.to) == k);
    });
}

std::vector<PlRenamed> PlaylistEdits::take_renamed()
{
    std::vector<PlRenamed> out;
    for (auto it = moves_.begin(); persist_ && it != moves_.end();) {
        PersistBatch b;
        if (!persist_->take_batch(it->seq, b)) {
            ++it;
            continue;
        }
        Move m = std::move(*it);
        it = moves_.erase(it);
        auto e = edits_.find(m3u_fold(m.to));
        if (!here(m) || e == edits_.end() || e->second.moving != m.seq)
            continue;
        Edit& d = e->second;
        d.moving = 0;
        PlRenamed r{m.from, m.to, m.name, b.at != MoveAt::Old, d.gone};
        bool fresh = reread_owed_ && !d.dirty && !d.gone;
        std::string at = m3u_fold(r.ok ? m.to : m.from), left = m3u_fold(r.ok ? m.from : m.to);
        if (r.ok) {
            d.adopted = b.at == MoveAt::Tmp;
            if (left != at)
                waits_.rekey(left, at);
            log_list(persist_, log_, file_of(m.from), m.from, d.logged, {}, true, m.by, m.from);
            log_list(persist_, log_, file_of(m.to), m.to, d.logged, {}, false, m.by, m.from);
            settle(d);
            if (ordered_)
                save_order();
        } else {
            order_name(m.to, m.from);
            Edit back = std::move(d);
            edits_.erase(e);
            back.d.list.source = m.from;
            back.d.list.name = m.name;
            back.adopted = m.adopted;
            settle(edits_[at] = std::move(back));
        }
        auto refill = [this](const std::string& k, bool tomb) {
            auto f = edits_.find(k);
            if (f != edits_.end() && (!tomb || f->second.gone) && !fill(f->second))
                edits_.erase(f);
        };
        if (fresh) {
            refill(at, false);
            if (left != at)
                refill(left, true);
        }
        rev_++;
        out.push_back(std::move(r));
    }
    if (std::none_of(moves_.begin(), moves_.end(), [this](const Move& m) { return here(m); }))
        reread_owed_ = false;
    return out;
}

void PlaylistEdits::poll(const std::string& card_id, uint32_t card_gen, bool holding, bool at_rest, bool card_ok)
{
    for (const std::string& key : waits_.poll(persist_, card_id, card_gen, holding, card_ok && !holding && at_rest,
                                              at_rest)) {
        bool in = area_rel(key);
        if (key == (in ? kAreaPrefix : "") + std::string(kListOrderFile)) {
            fprintf(stderr, "funeos: playlist order write failed%s\n", in == area() ? ", reread" : "");
            if (in != area())
                continue;
            ordered_ = false;
            ordered_ = find_order();
            rev_++;
            continue;
        }
        auto it = edits_.find(key);
        if (it == edits_.end())
            continue;
        if (it->second.moving || renaming(key)) {
            reread_owed_ = true;
            continue;
        }
        fprintf(stderr, "funeos: playlist write failed, reread from the %s\n", in ? "internal storage" : "card");
        if (!fill(it->second))
            edits_.erase(it);
        rev_++;
    }
}

}
