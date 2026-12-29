#include "favorites.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <unistd.h>
#include <unordered_set>
#include <utility>

#include "../board/board.h"
#include "../core/log.h"
#include "../core/prof.h"
#include "../lib/art.h"
#include "../lib/index.h"
#include "../lib/library.h"
#include "../lib/persist.h"
#include "../lib/taken.h"
#include "../lib/util.h"

namespace fd {

namespace {

constexpr size_t kOwedMax = 256;

}

void Favorites::attach(Persist* p, const std::string& root, const std::string& data_dir, const std::string& source,
                       const std::string& name)
{
    persist_ = p;
    root_ = root;
    data_ = data_dir;
    d_.dir = dir_of(source);
    d_.list.name = name;
    d_.list.source = source;
}

void Favorites::reload() { waiting_++; }

void Favorites::reread(ArtService* art)
{
    art_ = art;
    replayed_ = stuck_ = parked_ = false;
    retry();
}

void Favorites::retry()
{
    again();
    reload();
    if (art_ && art_->running()) {
        art_->fetch(file());
        return;
    }
    std::vector<uint8_t> raw;
    loaded(read_or_tmp(file(), raw, kListReadMax), raw, leftovers(file()));
}

void Favorites::loaded(int status, const std::vector<uint8_t>& raw, unsigned left)
{
    if (waiting_ > 0)
        waiting_--;
    if (waiting_ > 0)
        return;
    if (status < 0) {
        fprintf(stderr, "funeos: %s %s: %s\n", d_.list.name.c_str(), file().c_str(), strerror(-status));
        ready_ = false;
        failed_ = true;
        d_.doc = M3u{};
        d_.index();
        index();
        return;
    }
    failed_ = entered_ = false;
    there_ = status > 0;
    bare_ = !there_ || access(bare_file().c_str(), F_OK) == 0;
    marked_ = there_ ? nullptr : std::make_shared<std::atomic<bool>>(false);
    moved_.reset();
    d_.doc = status > 0 ? m3u_parse(raw, d_.dir, root_) : M3u{};
    list_logged(*logged_, m3u_rows(d_.doc));
    ready_ = true;
    adopted_ = status == 2;
    uint32_t crc = status > 0 ? crc32(raw.data(), raw.size()) : 0;
    std::vector<Owed> owed = std::exchange(owed_, {});
    auto held = std::find_if(owed.rbegin(), owed.rend(), [&](const Owed& o) {
        return status > 0 && std::find(o.crcs.begin(), o.crcs.end(), crc) != o.crcs.end();
    });
    LogBy by = LogBy::Unit;
    for (auto o = held.base(); o != owed.end(); ++o)
        if (link(o->moved, o->fold) > 0) {
            by = o->by;
            owed_.push_back(std::move(*o));
        }
    bool due = status == 2 || !owed_.empty();
    if (!due)
        replayed_ = stuck_ = false;
    if (persist_ && due && !stuck_ && !parked_) {
        replayed_ = true;
        save(by);
    }
    if (persist_ && status > 0 && !parked_) {
        if (left & 1)
            persist_->remove(file() + ".tmp", file());
        if (left & 2)
            persist_->remove(file() + ".new", file());
    }
    resolve();
}

std::function<bool()> Favorites::mark_first() const
{
    uint64_t card = log_ && !data_.empty() ? log_->card() : 0;
    return [log = log_, card, key = hash64(d_.list.source), path = bare_file(), marked = marked_] {
        LogRec r;
        if (!card || *marked)
            return true;
        if (log->findable(card) && !log->find(card, LogKind::Playlist, key, r)) {
            *marked = true;
            return true;
        }
        *marked = write_atomic(path, "", 0, "", board::kDataMode, WriteForm::Synced);
        if (!*marked)
            fprintf(stderr, "funeos: %s not written: %s\n", path.c_str(), strerror(errno));
        return marked->load();
    };
}

uint64_t Favorites::save(LogBy by, const std::shared_ptr<ListIn>& in, bool same, const std::shared_ptr<TakeLook>& beat)
{
    if (!persist_)
        return 0;
    std::vector<uint8_t> bytes = m3u_bytes(d_.doc);
    uint32_t crc = crc32(bytes.data(), bytes.size());
    uint64_t size = bytes.size();
    uint64_t seq = 0;
    if (!same || adopted_) {
        if (marked_) {
            auto own = std::make_shared<const std::vector<uint8_t>>(std::move(bytes));
            std::vector<Segment> segs = {{own->data(), own->size()}};
            seq = persist_->write(file(), own, std::move(segs), 0644, WriteForm::Synced, mark_first());
        } else {
            seq = persist_->write(file(), std::move(bytes), adopted_ ? file() + ".new" : "", 0644, WriteForm::Synced);
        }
        waits_.add(seq, d_.list.source);
        there_ = true;
    }
    std::move(owed_.begin(), owed_.end(), std::back_inserter(sent_));
    owed_.clear();
    if (!sent_.empty())
        sent_.back().crcs.push_back(crc);
    std::vector<std::string> rows = m3u_rows(d_.doc);
    log_list(persist_, log_, file(), d_.list.source, logged_, std::move(rows), false, by, "", crc, size, in, beat,
             moved_);
    return seq;
}

size_t Favorites::add_bytes(const std::vector<uint32_t>& tracks) const
{
    return snap_ ? list_add_bytes(d_, *snap_, tracks, true, true) : 0;
}

bool Favorites::poll(const std::string& card_id, uint32_t card_gen, bool holding, bool at_rest, bool card_ok)
{
    bool wrote = waits_.pending();
    if (waits_.poll(persist_, card_id, card_gen, holding, card_ok && !holding && at_rest).empty()) {
        if (wrote && !waits_.pending()) {
            sent_.clear();
            moved_.reset();
            replayed_ = stuck_ = false;
        }
        return false;
    }
    fprintf(stderr, "funeos: %s write failed, reread from the card\n", d_.list.name.c_str());
    stuck_ = replayed_;
    retry();
    return true;
}

void Favorites::set_library(std::shared_ptr<const Snapshot> s, std::vector<std::string> not_read,
                            std::shared_ptr<const KeyTable> keys)
{
    snap_ = std::move(s);
    keys_ = keys && keys->of(snap_) ? std::move(keys) : nullptr;
    not_read_ = std::move(not_read);
    resolve();
}

void Favorites::resolve()
{
    int64_t t0 = prof::mono_ns();
    uint32_t passes = d_.fold_passes();
    std::vector<M3uItem> owed;
    d_.resolve(snap_.get(), data_, not_read_, keys_.get(), aside_ ? &owed : nullptr);
    ++*match_seq_;
    match_due_ = !owed.empty();
    index();
    log_info("funeos: %s matched, %zu songs, %u not found, in %lld us, path passes %u, %zu left to the worker\n",
             d_.list.name.c_str(), d_.list.tracks.size(), d_.list.skipped,
             (long long)((prof::mono_ns() - t0) / 1000), d_.fold_passes() - passes, owed.size());
    if (match_due_)
        match_aside(std::move(owed));
}

void Favorites::match_aside(std::vector<M3uItem> items)
{
    struct Match {
        ListDoc d;
        int64_t us = 0;
    };
    auto m = std::make_shared<Match>();
    m->d.dir = d_.dir;
    m->d.doc.items = std::move(items);
    int64_t asked = prof::mono_ns();
    uint32_t seq = *match_seq_;
    aside_(
        [m, seq, last = match_seq_, snap = snap_, keys = keys_, data = data_, unread = not_read_] {
            if (seq != *last)
                return;
            int64_t t0 = prof::mono_ns();
            m->d.resolve(snap.get(), data, unread, keys.get());
            m->us = (prof::mono_ns() - t0) / 1000;
        },
        [this, m, asked, seq] {
            if (seq != *match_seq_)
                return;
            int64_t t0 = prof::mono_ns();
            match_landed(m->d);
            log_info("funeos: %s matched by the worker, %zu songs, %u not found, in %lld us, path passes %u, taken in "
                     "%lld us, %lld ms after the ask\n",
                     d_.list.name.c_str(), d_.list.tracks.size(), d_.list.skipped, (long long)m->us,
                     m->d.fold_passes(), (long long)((prof::mono_ns() - t0) / 1000),
                     (long long)((prof::mono_ns() - asked) / 1000000));
        });
}

void Favorites::match_landed(const ListDoc& d)
{
    std::vector<uint32_t> was = d_.list.tracks;
    uint32_t skipped = d_.list.skipped;
    std::vector<M3uItem> left;
    match_due_ = false;
    d_.land(d);
    d_.resolve(snap_.get(), data_, not_read_, keys_.get(), &left);
    if (d_.list.tracks != was || d_.list.skipped != skipped)
        index();
}

void Favorites::finish()
{
    if (!match_due_)
        return;
    match_due_ = false;
    ++*match_seq_;
    d_.resolve(snap_.get(), data_, not_read_, keys_.get());
    index();
}

void Favorites::index()
{
    sorted_ = d_.list.tracks;
    std::sort(sorted_.begin(), sorted_.end());
    rev_++;
}

bool Favorites::has(uint32_t track) const { return std::binary_search(sorted_.begin(), sorted_.end(), track); }

long Favorites::set(uint32_t track, bool on, LogBy by)
{
    PathRec rec;
    if (!editable() || !snap_ || track >= snap_->tracks() || !snap_->path(track, rec))
        return -1;
    finish();
    if (on == has(track))
        return 0;
    if (!on)
        return drop({track}, by) ? 0 : -1;
    std::string rel = d_.place(rec);
    int cue = track_sub(snap_->track(track));
    bool held = d_.claim(rel, cue, track);
    if (!held && bytes() + add_bytes({track}) > kListReadMax)
        return kListFull;
    if (!held) {
        M3uItem& it = d_.doc.items[m3u_insert(d_.doc, 0, rel, d_.dir, cue)];
        it.ref = track;
        it.at = d_.since(rec);
    }
    d_.index();
    if (!held)
        save(by);
    index();
    return 0;
}

bool Favorites::drop(const std::vector<uint32_t>& tracks, LogBy by)
{
    if (!editable())
        return false;
    finish();
    for (size_t i = d_.doc.items.size(); i-- > 0;)
        if (d_.doc.items[i].entry &&
            std::find(tracks.begin(), tracks.end(), d_.doc.items[i].ref) != tracks.end()) {
            size_t u = m3u_unit(d_.doc, i);
            m3u_erase(d_.doc, i);
            i = u;
        }
    d_.index();
    save(by);
    index();
    return true;
}

bool Favorites::clear(LogBy by)
{
    if (!editable())
        return false;
    for (size_t i = d_.doc.items.size(); i-- > 0;)
        if (d_.doc.items[i].entry) {
            size_t u = m3u_unit(d_.doc, i);
            m3u_erase(d_.doc, i);
            i = u;
        }
    d_.index();
    save(by);
    index();
    return true;
}

bool Favorites::add(const std::vector<uint32_t>& tracks, int& added, LogBy by)
{
    if (!editable() || !snap_)
        return false;
    finish();
    added = d_.add(*snap_, tracks, true, true);
    if (added)
        save(by);
    index();
    return true;
}

long Favorites::remove_row(size_t row, uint32_t track, LogBy by)
{
    long r = editable() ? d_.remove_row(row, track) : -1;
    if (r < 0)
        return r;
    save(by);
    index();
    return r;
}

long Favorites::move_row(size_t row, uint32_t track, int d, LogBy by)
{
    long to = editable() ? d_.move_row(row, track, d) : -1;
    if (to < 0)
        return to;
    save(by);
    index();
    return to;
}

long Favorites::move_to(size_t row, uint32_t track, size_t to, LogBy by)
{
    long at = editable() ? d_.move_to(row, track, to) : -1;
    if (at < 0)
        return at;
    save(by);
    index();
    return at;
}

int Favorites::link(const std::vector<M3uMove>& moved, bool fold)
{
    M3u doc = d_.doc;
    M3uRoute route(moved, fold,
                   [this](const std::string& rel) { return m3u_there(media_path(root_, board::kUserArea, rel)); });
    bool hit = m3u_relink(doc, d_.dir, route, route.after(d_.list.source));
    for (M3uItem& it : d_.doc.items)
        if (area_rel(it.rel) == route.area())
            it.at = 0;
    if (!hit)
        return 0;
    bool any = false;
    for (size_t i = 0; i < doc.items.size(); i++)
        any = any || doc.items[i].rel != d_.doc.items[i].rel;
    if (!any)
        return 0;
    if (m3u_size(doc) > kListReadMax) {
        fprintf(stderr, "funeos: %s not relinked: %s\n", d_.list.name.c_str(), strerror(EFBIG));
        return -1;
    }
    auto rows = std::make_shared<ListMoved>(moved_ ? *moved_ : ListMoved());
    for (size_t i = 0; i < doc.items.size(); i++)
        if (const M3uItem &now = doc.items[i], &was = d_.doc.items[i]; now.rel != was.rel)
            rows->from[track_key(now.rel, now.cue)] = track_key(was.rel, was.cue);
    moved_ = std::move(rows);
    d_.take(std::move(doc));
    return 1;
}

uint32_t Favorites::relink(const std::vector<M3uMove>& moved, bool fold, LogBy by, uint32_t& refused)
{
    if (!editable()) {
        refused += !owe(moved, fold, by);
        return 0;
    }
    finish();
    int n = link(moved, fold);
    refused += n < 0;
    if (n <= 0)
        return 0;
    owed_.push_back({moved, fold, by, {}});
    save(by);
    resolve();
    return 1;
}

ListTook Favorites::take_rows(const std::shared_ptr<ListIn>& in, Favorites& other, std::string& why)
{
    if (waiting_ > 0 || other.waiting_ > 0)
        return ListTook::Later;
    if (!persist_ || !log_) {
        why = "not written";
        return ListTook::No;
    }
    if (!editable() || !other.editable()) {
        why = failed_ || other.failed_ ? "not readable" : "in use";
        return ListTook::No;
    }
    finish();
    in->other = other.d_.list.source;
    auto work = [log = log_, in](TakeLook& l) { list_later(*log, *in, l); };
    if (!take_looked(*persist_, in->look, rev_ + other.rev_, work))
        return ListTook::Later;
    if (!in->look->later.empty()) {
        why = "changed";
        return ListTook::No;
    }
    for (ListRowIn& r : in->rows) {
        r.lost = in->look->lost.count(r.key) != 0;
        r.even = in->look->even.count(r.key) != 0;
    }
    ListBuilt b = list_take(d_.doc, d_.dir, root_, d_.list.source, in->rows, in->had);
    if (b.why) {
        why = b.why;
        return ListTook::No;
    }
    std::unordered_set<uint64_t> lost(b.lost.begin(), b.lost.end()), unfit(b.unfit.begin(), b.unfit.end());
    for (ListRowIn& r : in->rows) {
        r.lost = lost.count(r.key) != 0;
        if (unfit.count(r.key))
            in->look->beaten.erase(r.row);
    }
    d_.doc = std::move(b.doc);
    in->through = std::move(b.through);
    in->refused = b.no.size();
    in->took.no = std::move(b.no);
    in->took.unfit = std::move(b.unfit);
    save(LogBy::Unit, in, b.same && there_);
    resolve();
    if (in->look->beaten.empty())
        return ListTook::Yes;
    M3u doc = other.d_.doc;
    other.drop_rows(in->look);
    in->took.end = [in = in.get(), &other, rev = other.rev_, doc = std::move(doc)] {
        if (!in->took.took && other.rev_ == rev)
            other.put_doc(doc);
    };
    return ListTook::Yes;
}

void Favorites::drop_rows(const std::shared_ptr<TakeLook>& beat)
{
    M3u doc = d_.doc;
    for (size_t i = doc.items.size(); i-- > 0;)
        if (const M3uItem& it = doc.items[i];
            it.entry && !it.rel.empty() && beat->beaten.count(log_rel(track_key(it.rel, it.cue)))) {
            size_t u = m3u_unit(doc, i);
            m3u_erase(doc, i);
            i = u;
        }
    put_doc(std::move(doc), beat);
}

void Favorites::put_doc(M3u doc, const std::shared_ptr<TakeLook>& beat)
{
    d_.doc = std::move(doc);
    d_.index();
    save(LogBy::Unit, nullptr, false, beat);
    index();
}

int Favorites::bring_back(const Favorites& other)
{
    std::string copy = file() + kListBefore;
    std::vector<uint8_t> raw;
    if (!editable() || !other.editable() || !persist_ || !read_file(copy, raw, kListReadMax))
        return -1;
    finish();
    std::unordered_set<std::string> skip;
    for (const std::string& r : m3u_rows(other.d_.doc))
        skip.insert(log_rel(r));
    std::vector<std::string> was = m3u_rows(m3u_parse(raw, d_.dir, root_));
    ListBuilt b = list_take(d_.doc, d_.dir, root_, d_.list.source,
                            list_missing(d_.list.source, was, m3u_rows(d_.doc), skip), {});
    if (b.why) {
        fprintf(stderr, "funeos: %s not brought back: %s\n", d_.list.name.c_str(), b.why);
        return -1;
    }
    d_.doc = std::move(b.doc);
    if (!b.same) {
        save(LogBy::Unit);
        resolve();
    }
    std::vector<uint8_t> now = m3u_bytes(d_.doc);
    persist_->call(
        copy,
        [copy, path = file(), size = now.size(), crc = crc32(now.data(), now.size())] {
            std::vector<uint8_t> in;
            if (!read_file(path, in, size + 1) || in.size() != size || crc32(in.data(), in.size()) != crc)
                return;
            if (unlink(copy.c_str()) == 0)
                fsync_dir(dir_of(copy));
            else if (errno != ENOENT)
                fprintf(stderr, "funeos: %s not removed: %s\n", copy.c_str(), strerror(errno));
        },
        {}, false);
    return (int)b.added;
}

void Favorites::enter()
{
    if (entered_ || !editable() || !there_ || !persist_ || !log_ ||
        !log_->findable(log_->card()))
        return;
    entered_ = true;
    list_finds(persist_, log_, file(), d_.list.source, logged_, bare_ ? bare_file() : "");
}

bool Favorites::owe(const std::vector<M3uMove>& moved, bool fold, LogBy by)
{
    if (owed_.size() >= kOwedMax) {
        fprintf(stderr, "funeos: %s not relinked: %zu moves wait for the list\n", d_.list.name.c_str(), owed_.size());
        return false;
    }
    owed_.push_back({moved, fold, by, {}});
    return true;
}

void Favorites::again()
{
    owed_.insert(owed_.begin(), std::make_move_iterator(sent_.begin()), std::make_move_iterator(sent_.end()));
    sent_.clear();
}

bool Hearts::moving(uint32_t track) const
{
    return !moving_.empty() && snap_ && track < snap_->tracks() &&
           std::find(moving_.begin(), moving_.end(), snap_->track(track).id) != moving_.end();
}

Heart Hearts::of(uint32_t track) const
{
    if (!favs_)
        return Heart::None;
    if (moving(track))
        return Heart::Disliked;
    return favs_->has(track) ? Heart::Favorite : dislikes_->has(track) ? Heart::Disliked : Heart::None;
}

void Hearts::finish()
{
    if (!favs_)
        return;
    favs_->finish();
    dislikes_->finish();
}

long Hearts::set(uint32_t track, Heart to, LogBy by)
{
    if (!favs_ || !snap_ || track >= snap_->tracks())
        return -1;
    stuck_ = false;
    finish();
    uint64_t id = snap_->track(track).id;
    if (to == Heart::Disliked) {
        if (long r = dislikes_->set(track, true, by); r < 0)
            return r;
        if (favs_->has(track) && !moving(track))
            moving_.push_back(id);
        return 0;
    }
    if (to == Heart::Favorite)
        if (long r = favs_->set(track, true, by); r < 0)
            return r;
    moving_.erase(std::remove(moving_.begin(), moving_.end(), id), moving_.end());
    if (to == Heart::Favorite)
        return 0;
    if (long r = favs_->set(track, false, by); r < 0)
        return r;
    return dislikes_->ready() ? dislikes_->set(track, false, by) : 0;
}

void Hearts::settle(bool can_write, LogBy by)
{
    std::vector<uint32_t> leave, both;
    for (uint32_t t : favs_->list().tracks)
        if (t < snap_->tracks() && dislikes_->has(t))
            (moving(t) ? leave : both).push_back(t);
    moving_.clear();
    if (can_write && !stuck_ && !leave.empty())
        favs_->drop(leave, by);
    if (can_write && !stuck_ && !both.empty())
        dislikes_->drop(both, by);
    seen_ = rev();
}

void Hearts::poll(const std::string& card_id, uint32_t card_gen, bool holding, bool at_rest, bool card_ok)
{
    if (!favs_)
        return;
    bool f = favs_->poll(card_id, card_gen, holding, at_rest, card_ok);
    bool d = dislikes_->poll(card_id, card_gen, holding, at_rest, card_ok);
    stuck_ = stuck_ || f || d;
}

bool Hearts::take_lost()
{
    bool f = favs_ && favs_->take_lost(), d = dislikes_ && dislikes_->take_lost();
    return f || d;
}

void Hearts::set_library(std::shared_ptr<const Snapshot> s, const std::vector<std::string>& not_read,
                         const std::shared_ptr<const KeyTable>& keys)
{
    if (!favs_)
        return;
    favs_->set_library(s, not_read, keys);
    dislikes_->set_library(s, not_read, keys);
    snap_ = std::move(s);
}

void Hearts::attach_card(const std::string& dir)
{
    if (!favs_)
        return;
    favs_->attach_card(dir);
    dislikes_->attach_card(dir);
    moving_.clear();
    stuck_ = false;
}

void Hearts::set_card(const std::string& id, uint32_t gen)
{
    if (!favs_)
        return;
    favs_->set_card(id, gen);
    dislikes_->set_card(id, gen);
}

}
