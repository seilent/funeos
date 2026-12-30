#include "land.h"

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <sys/stat.h>
#include <utility>

#include "../core/clock.h"
#include "../lib/index.h"
#include "../lib/playlists.h"
#include "../lib/section.h"
#include "../lib/util.h"
#include "../link/proto.h"
#include "../web/upload.h"

namespace fd {

namespace {

std::string rel_of(bool area, const std::string& name) { return area ? kAreaPrefix + name : name; }

bool passes(uint8_t code, const std::string& text)
{
    return code == proto::err::noCard ||
           (code == proto::err::busy &&
            (text == "hold" || text == "mtp" || text == "card" || text == "cardfw" || text == "ended" ||
             text == "moves"));
}

bool writes(SyncHand h)
{
    return h == SyncHand::Room || h == SyncHand::Offer || h == SyncHand::Data || h == SyncHand::Mark ||
           h == SyncHand::End || h == SyncHand::Take || h == SyncHand::Want || h == SyncHand::Store ||
           h == SyncHand::Names || h == SyncHand::Time || h == SyncHand::Gone;
}

WebOrigin list_origin(const std::string& list)
{
    return fold_lower(list.substr(0, list.find('/'))) == "playlists" ? WebOrigin::List : WebOrigin::Tracks;
}

bool station_list(const std::string& root, const std::string& name)
{
    std::vector<uint8_t> raw;
    return m3u_in_radio(name) && read_file(root + "/" + name, raw, kListReadMax) && m3u_stations(name, raw);
}

bool as_judged(ChgLog& log, uint64_t storage, LogKind kind, const std::string& root, const SwapItem& i,
               struct stat& st)
{
    const std::string& name = i.pair.from;
    LogRec r;
    LogEntry was;
    return log.find(storage, kind, hash64(name), r) && !r.tomb && log_parse(r.entry, was) &&
           !(was.item.flags & kLogGone) && r.hlc == i.hlc && r.origin == i.origin &&
           lstat((root + "/" + name).c_str(), &st) == 0 &&
           (kind != LogKind::Playlist || !station_list(root, name)) &&
           (kind != LogKind::File ||
            ((uint64_t)st.st_size == was.item.size && st.st_mtime >> 1 == was.item.mtime >> 1));
}

}

SyncLand::Job& SyncLand::add(Step s, uint32_t id, bool area, std::shared_ptr<WebCardJob> job)
{
    jobs_.emplace_back();
    Job& j = jobs_.back();
    j.step = s;
    j.id = id;
    j.area = area;
    j.job = std::move(job);
    return j;
}

void SyncLand::no(uint32_t id, uint8_t code, const std::string& text, bool again, bool in_use)
{
    SyncBack b;
    b.what = SyncTell::Not;
    b.id = id;
    b.code = code;
    b.text = text;
    b.again = again;
    b.held = passes(code, text);
    b.in_use = in_use;
    desk_.back(std::move(b));
}

void SyncLand::back(SyncTell what, uint32_t id, uint64_t offset)
{
    SyncBack b;
    b.what = what;
    b.id = id;
    b.offset = offset;
    desk_.back(std::move(b));
}

void SyncLand::drop(bool discard)
{
    if (!file_)
        return;
    std::unique_ptr<File> f = std::move(file_);
    f->part->closed = 1;
    if (!f->open)
        return;
    add(Step::Close, f->id, f->area, store(f->area)->put_close(f->part, true));
    if (discard) {
        WebCancel c;
        c.name = f->part->name;
        c.key = store(f->area)->key();
        add(Step::Gone, f->id, f->area, store(f->area)->put_cancel({c}, {}, {}));
    }
}

void SyncLand::room(const SyncPass& p)
{
    WebCards* s = store(p.area);
    if (!s)
        return;
    add(Step::Prep, p.id, p.area, s->prep());
    WebPlanReq q;
    q.dir = rel_of(p.area, "");
    if (p.area)
        q.dir.pop_back();
    q.bytes = p.offset;
    q.files = p.files;
    q.booked = p.area ? 0 : o_.booked();
    add(Step::Room, p.id, p.area, s->plan(std::move(q)));
}

void SyncLand::offer(SyncPass p)
{
    WebCards* s = store(p.area);
    rest_ = false;
    if (!s) {
        no(p.id, proto::err::notFound, "no storage");
        return;
    }
    if (!p.storage || o_.storage(p.area) != p.storage) {
        no(p.id, proto::err::noCard, "card changed");
        return;
    }
    file_ = std::make_unique<File>();
    file_->storage = p.storage;
    file_->id = p.id;
    file_->area = p.area;
    file_->put.path = rel_of(p.area, p.entry.item.name);
    file_->put.size = p.entry.item.size;
    file_->put.mtime = p.entry.item.mtime;
    file_->put.busy = o_.busy();
    file_->put.replace = p.replace;
    file_->page = p.page;
    file_->own = p.own;
    file_->mine = p.mine;
    file_->put.booked = p.area ? 0 : o_.booked();
    file_->part = std::make_shared<WebPart>();
    file_->entry = std::move(p.entry);
    add(Step::Check, p.id, p.area, s->put_check(file_->put));
}

void SyncLand::look(const SyncPass& p)
{
    WebCards* s = store(p.area);
    if (!s) {
        no(p.id, proto::err::notFound, "no storage");
        return;
    }
    if (p.entry.kind != LogKind::File) {
        look(p.id, p.area, art_store_rels(p.entry.kind, p.entry.key, p.entry.item.name, p.area));
        return;
    }
    std::string rel = rel_of(p.area, p.entry.item.name);
    Job& j = add(Step::Look, p.id, p.area, s->open_file(rel));
    j.rel = std::move(rel);
    j.holds = s->holds();
}

void SyncLand::look(uint32_t id, bool area, std::vector<std::string> rels)
{
    WebCards* s = store(area);
    if (rels.empty()) {
        no(id, proto::err::notFound, "not found");
        return;
    }
    Job& j = add(Step::Look, id, area, s->open_stream(rels.front()));
    j.rel = std::move(rels.front());
    j.more.assign(std::make_move_iterator(rels.begin() + 1), std::make_move_iterator(rels.end()));
    j.holds = s->holds();
}

bool SyncLand::copied(const SyncPass& p, std::string& why)
{
    if (!p.list || !p.list->losses || p.list->list == kFavoritesFile || p.list->list == kDislikedFile)
        return true;
    if (std::exchange(copy_run_, p.run) != p.run)
        copies_.clear();
    const bool area = p.list->area;
    const std::string source = rel_of(area, p.list->list);
    auto [it, fresh] = copies_.emplace(source, nullptr);
    if (fresh) {
        WebTrashPut q;
        q.path = source;
        q.from = o_.root(area) + "/" + p.list->list;
        q.origin = list_origin(p.list->list);
        q.once = true;
        it->second = store(area)->put_trash(std::move(q));
        return false;
    }
    if (it->second && !it->second->ready())
        return false;
    std::shared_ptr<WebCardJob> job = std::exchange(it->second, nullptr);
    if (!job || !job->code)
        return true;
    copies_.erase(it);
    const bool waits = job->code == proto::err::busy || job->code == proto::err::noCard;
    why = waits ? "hold" : job->code == proto::err::noSpace ? kSyncTrashFull : "not written";
    return false;
}

bool SyncLand::give(const SyncPass& p)
{
    if (p.storage && o_.storage(p.area) != p.storage) {
        no(p.id, proto::err::noCard, "card changed");
        return true;
    }
    if (p.page && !o_.consent->is(p.page)) {
        no(p.id, proto::err::busy, "page closed");
        return true;
    }
    const auto& ask = p.what == SyncHand::Own ? o_.own : p.what == SyncHand::Take ? o_.take : o_.art;
    std::string why = ask ? "" : "not here";
    bool held = false;
    if (std::shared_ptr<Took> t = ask && copied(p, why) ? ask(p, why, held) : nullptr) {
        owned_ = owned_ || p.what == SyncHand::Own;
        owns_.push_back({p, std::move(t)});
        return true;
    }
    if (why.empty())
        return false;
    bool later = why == "changed" || why == "not written" || why == kSyncTrashFull || why == kSyncNotKept;
    uint8_t code = later ? proto::err::staleRev : proto::err::refused;
    no(p.id, held || why == "hold" ? proto::err::busy : code, why, false, held);
    return true;
}

void SyncLand::owned()
{
    while (!owns_.empty() && owns_.front().took->done) {
        auto [p, t] = std::move(owns_.front());
        const uint32_t id = p.id;
        owns_.pop_front();
        if (std::function<void()> end = std::exchange(t->end, nullptr))
            end();
        if (t->held || t->in_use) {
            no(id, t->held ? proto::err::noCard : proto::err::busy, t->held ? "card changed" : "in use", false,
               !t->held);
            continue;
        }
        if (t->copy) {
            t->again();
            later_.push_front(std::move(p));
            continue;
        }
        if (t->want && t->took) {
            back(SyncTell::Ready, id, 0);
            continue;
        }
        if (p.list && t->took && p.list->list != kFavoritesFile && p.list->list != kDislikedFile) {
            landed_at_ = clock_ms(CLOCK_MONOTONIC);
            paths_.push_back(o_.root(p.area) + "/" + p.list->list);
        }
        for (const auto& n : t->no) {
            SyncBack b;
            b.what = SyncTell::Missed;
            b.id = id;
            b.name = n.first;
            b.text = n.second;
            desk_.back(std::move(b));
        }
        SyncBack b;
        b.what = SyncTell::Landed;
        b.id = id;
        b.size = t->took;
        b.unfit = t->unfit;
        desk_.back(std::move(b));
    }
}

void SyncLand::shut(uint32_t id)
{
    for (Job& j : jobs_)
        if (j.step == Step::Look && j.id == id)
            j.shut = true;
    auto it = seen_.find(id);
    if (it == seen_.end())
        return;
    store(it->second.area)->close_stream(it->second.fd, it->second.rel);
    seen_.erase(it);
}

WebKeep SyncLand::keep(const LogEntry& e, bool area, bool replace, bool own, const RowHad& mine, uint32_t page) const
{
    WebKeep k;
    const uint64_t storage = o_.storage(area);
    k.mtime = e.item.mtime;
    if (!page) {
        k.after = [apply = o_.apply, storage, e](int64_t mtime) {
            LogEntry x = e;
            if (mtime >= 0)
                x.item.mtime = mtime;
            LogPut r = apply(storage, x);
            if (r != LogPut::Stored && r != LogPut::Older)
                fprintf(stderr, "funeos: sync entry of %s not stored: %d\n", x.item.name.c_str(), (int)r);
            return r == LogPut::Stored || r == LogPut::Older;
        };
        return k;
    }
    auto item = std::make_shared<SwapItem>();
    CardSwap* swap = store(area)->swap();
    const std::string root = o_.root(area), top = root + "/" + kCardDir;
    item->pair.from = e.item.name;
    item->pair.entry = e;
    item->hlc = mine.stamp;
    item->origin = mine.origin;
    item->own = own;
    k.before = [item, swap, root, top, page, replace, storage, log = o_.log, consent = o_.consent, song = o_.song,
                rel = rel_of(area, e.item.name)](uint32_t seq) -> std::string {
        struct stat st;
        if (replace && !consent->is(page))
            return "page closed";
        LogRest rest = log->rest(storage);
        if (!swap || swap->open() || !rest.settled)
            return "hold";
        if (song && song() == hash64(rel))
            return "in use";
        if (!as_judged(*log, storage, LogKind::File, root, *item, st))
            return "changed";
        if (!replace)
            return "";
        item->seq = seq;
        item->size = (uint64_t)st.st_size;
        item->mtime = (int64_t)st.st_mtime;
        SwapRecord rec;
        rec.items = {*item};
        return swap->write(top, std::move(rec));
    };
    k.after = [item, swap, top, replace](int64_t mtime) {
        return swap->enter(*item, mtime) && (!replace || swap->clear(top, false));
    };
    return k;
}

void SyncLand::time(const SyncPass& p)
{
    WebCards* s = store(p.area);
    if (!s || !p.storage || o_.storage(p.area) != p.storage)
        return no(p.id, proto::err::noCard, "card changed");
    add(Step::Time, p.id, p.area, s->retime(p.entry.item.name, keep(p.entry, p.area, false, true, p.mine, p.page)));
}

void SyncLand::names(SyncPass p)
{
    WebCards* s = store(p.area);
    if (!s || !p.storage || o_.storage(p.area) != p.storage)
        return no(p.id, proto::err::noCard, "card changed");
    naming_ = std::make_unique<Naming>();
    naming_->id = p.id;
    naming_->area = p.area;
    naming_->items = p.names;
    desk_.naming = true;
    WebOpReq q;
    q.busy = o_.busy();
    q.cached = o_.lists();
    SwapRecord rec;
    rec.kind = SwapKind::Names;
    rec.items = std::move(p.names);
    auto before = [log = o_.log, storage = p.storage, song = o_.song, area = p.area](const SwapItem& i) -> std::string {
        LogRec r;
        LogEntry e;
        if (song && song() == hash64(rel_of(area, i.pair.from)))
            return "in use";
        if (!i.pair.theirs)
            return "";
        bool same = log->find(storage, LogKind::File, hash64(i.pair.from), r) && !r.tomb && log_parse(r.entry, e) &&
                    !(e.item.flags & kLogGone) && r.hlc == i.hlc && r.origin == i.origin;
        return same ? "" : "changed";
    };
    naming_->job = s->shift(std::move(rec), std::move(q), std::move(before));
}

void SyncLand::gone(SyncPass p)
{
    WebCards* s = store(p.area);
    if (!s || !p.storage || o_.storage(p.area) != p.storage)
        return no(p.id, proto::err::noCard, "card changed");
    if (!o_.consent->is(p.page))
        return no(p.id, proto::err::busy, "page closed");
    const std::string& first = p.names.front().pair.from;
    const LogKind kind = p.names.front().pair.entry.kind;
    const bool list = kind == LogKind::Playlist;
    if (list && o_.list_busy(rel_of(p.area, first)))
        return no(p.id, proto::err::busy, "in use", false, true);
    WebOpReq q;
    q.op = proto::val::CARD_OP_KIND::trash;
    q.origin = list ? list_origin(first) : WebOrigin::Tracks;
    q.busy = o_.busy();
    if (!list) {
        q.snap = o_.snap();
        q.queue = o_.queue();
    }
    naming_ = std::make_unique<Naming>();
    naming_->id = p.id;
    naming_->area = p.area;
    naming_->gone = true;
    naming_->items = p.names;
    desk_.naming = true;
    SwapRecord rec;
    rec.kind = SwapKind::Gone;
    rec.items = std::move(p.names);
    auto before = [log = o_.log, consent = o_.consent, song = o_.song, storage = p.storage, page = p.page, seen = p.seen,
                   area = p.area, root = o_.root(p.area), kind](SwapItem& i) -> std::string {
        struct stat st;
        if (!consent->is(page))
            return "page closed";
        if (!log->rest(storage).settled)
            return "hold";
        if (song && song() == hash64(rel_of(area, i.pair.from)))
            return "in use";
        if (!as_judged(*log, storage, kind, root, i, st) ||
            (kind == LogKind::Playlist && log->list_later(storage, i.pair.from, seen)))
            return "changed";
        i.size = (uint64_t)st.st_size;
        i.mtime = (int64_t)st.st_mtime;
        return "";
    };
    naming_->job = s->remove(std::move(rec), std::move(q), std::move(before));
}

void SyncLand::told(const WebCardJob& job)
{
    naming_->told = true;
    if (!naming_->gone)
        return;
    landed_at_ = clock_ms(CLOCK_MONOTONIC);
    paths_.insert(paths_.end(), job.changed.begin(), job.changed.end());
    if (naming_->items.front().pair.entry.kind == LogKind::Playlist)
        for (const std::string& l : job.trashed)
            lists_.push_back({naming_->area, l});
    else if (!job.drop_paths.empty())
        o_.lost(job.drop_tracks, job.drop_paths);
}

void SyncLand::lists()
{
    auto end = [&](const std::pair<bool, std::string>& l) {
        WebCards* s = store(l.first);
        if (s && s->swap() && s->swap()->state() != SwapState::None)
            return false;
        o_.list_gone(l.second);
        return true;
    };
    lists_.erase(std::remove_if(lists_.begin(), lists_.end(), end), lists_.end());
}

void SyncLand::named()
{
    if (!naming_ || !naming_->job->ready())
        return;
    const WebCardJob& job = *naming_->job;
    CardSwap* s = store(naming_->area)->swap();
    if (!naming_->told)
        told(job);
    if (!job.code && s && s->state() != SwapState::None && s->state() != SwapState::Open &&
        s->state() != SwapState::Unknown)
        return;
    if (job.code || !s || s->open()) {
        no(naming_->id, job.code ? job.code : (uint8_t)proto::err::unknown, job.code ? job.text : "not written");
    } else {
        SyncBack b;
        b.what = SyncTell::Named;
        b.id = naming_->id;
        b.size = naming_->items.size() - std::min(naming_->items.size(), job.failed_paths.size());
        for (size_t i = 0; i < job.failed_paths.size(); i++) {
            bool busy = job.failed_why[i] == proto::val::CARD_OP_FAIL::busy;
            (busy ? b.busy : b.unfit).push_back(hash64(log_rel(job.failed_paths[i])));
        }
        desk_.back(std::move(b));
    }
    naming_.reset();
    desk_.naming = false;
}

void SyncLand::end(const std::string& sha)
{
    File& f = *file_;
    if (f.put.replace && !o_.consent->is(f.page)) {
        no(f.id, proto::err::busy, "page closed");
        drop();
        return;
    }
    WebOpReq q;
    q.op = proto::val::CARD_OP_KIND::trash;
    q.origin = WebOrigin::Tracks;
    q.paths = {f.put.path};
    q.busy = o_.busy();
    WebKeep k = keep(f.entry, f.area, f.put.replace, f.own, f.mine, f.page);
    f.ended = true;
    add(Step::End, f.id, f.area, store(f.area)->put_end(f.part, sha, std::move(q), std::move(k)));
}

void SyncLand::pass(SyncPass p)
{
    bool mine = file_ && file_->id == p.id, open = mine && file_->open && !file_->ended;
    switch (p.what) {
    case SyncHand::Room:
        return room(p);
    case SyncHand::Offer:
        return offer(std::move(p));
    case SyncHand::Look:
        return look(p);
    case SyncHand::Own:
    case SyncHand::Take:
    case SyncHand::Want:
    case SyncHand::Store:
        if (!later_.empty() || !give(p))
            later_.push_back(std::move(p));
        return;
    case SyncHand::Names:
        return names(std::move(p));
    case SyncHand::Gone:
        return gone(std::move(p));
    case SyncHand::Time:
        return time(p);
    case SyncHand::Shut:
        return shut(p.id);
    case SyncHand::Rest:
        rest_ = true;
        ended_ = owned_ || !later_.empty();
        return;
    case SyncHand::Drop:
        if (mine && !file_->ended)
            drop(p.discard);
        return;
    case SyncHand::Data:
        if (open)
            add(Step::Data, p.id, file_->area, store(file_->area)->put_data(file_->part, p.offset, std::move(p.data)));
        return;
    case SyncHand::Mark:
        if (open)
            add(Step::Mark, p.id, file_->area, store(file_->area)->put_mark(file_->part, p.offset, std::move(p.data)));
        return;
    case SyncHand::End:
        if (open)
            end(p.data);
        return;
    }
}

void SyncLand::looked(Job& j)
{
    const WebOpenJob& o = static_cast<const WebOpenJob&>(*j.job);
    WebCards& s = *store(j.area);
    if (o.code) {
        if (!j.shut && o.code == proto::err::notFound && !j.more.empty())
            look(j.id, j.area, std::move(j.more));
        else if (!j.shut)
            no(j.id, o.code, o.text);
        return;
    }
    if (j.shut || s.holds() != j.holds) {
        s.close_stream(o.fd, j.rel);
        if (!j.shut)
            no(j.id, proto::err::busy, "hold");
        return;
    }
    struct stat st {};
    SyncBack b;
    b.what = SyncTell::File;
    b.id = j.id;
    b.fd = o.fd;
    b.size = o.size;
    b.mtime = fstat(o.fd, &st) == 0 ? (int64_t)st.st_mtime : -1;
    Seen& n = seen_[j.id];
    n.area = j.area;
    n.fd = o.fd;
    n.holds = j.holds;
    n.rel = j.rel;
    desk_.back(std::move(b));
}

void SyncLand::ended(Job& j)
{
    landed_at_ = clock_ms(CLOCK_MONOTONIC);
    paths_.insert(paths_.end(), j.job->changed.begin(), j.job->changed.end());
    if (j.job->more)
        gone_[j.area] += 2;
    if (j.job->code)
        no(j.id, j.job->code, j.job->text, j.job->code == proto::err::badValue,
           j.job->code == proto::err::busy && j.job->text == "in use");
    else
        back(SyncTell::Landed, j.id, 0);
    if (file_ && file_->id == j.id)
        file_.reset();
}

void SyncLand::open()
{
    File& f = *file_;
    f.put.busy = o_.busy();
    f.put.booked = f.area ? 0 : o_.booked();
    add(Step::Open, f.id, f.area, store(f.area)->put_open(f.put, f.part)).part = f.part;
}

void SyncLand::checked(Job& j)
{
    File& f = *file_;
    if (!j.job->code)
        return open();
    if (j.job->code != proto::err::notFound || f.dirs) {
        no(j.id, j.job->code, f.why.empty() ? j.job->text : f.why);
        file_.reset();
        return;
    }
    f.dirs = true;
    for (size_t at = f.area ? kAreaPrefixLen : 0; (at = f.put.path.find('/', at)) != std::string::npos; at++) {
        WebOpReq q;
        q.op = proto::val::CARD_OP_KIND::mkdir;
        q.paths = {f.put.path.substr(0, at)};
        add(Step::Dir, f.id, f.area, store(f.area)->op(std::move(q)));
    }
    add(Step::Check, f.id, f.area, store(f.area)->put_check(f.put));
}

void SyncLand::opened(Job& j)
{
    if (j.job->copy) {
        file_->copy = true;
        return;
    }
    if (j.job->code) {
        no(j.id, j.job->code, j.job->text);
        file_.reset();
        return;
    }
    if (j.job->more)
        gone_[j.area] += 2;
    file_->open = true;
    back(SyncTell::Ready, j.id, j.job->offset);
}

void SyncLand::ready(Job& j)
{
    const WebCardJob& job = *j.job;
    switch (j.step) {
    case Step::Look:
        return looked(j);
    case Step::End:
    case Step::Time:
        return ended(j);
    case Step::Prep:
        if (job.code)
            fprintf(stderr, "funeos: sync card prep: %s\n", job.text.c_str());
        else if (job.more)
            gone_[j.area] += kSyncGoneBatch;
        return;
    case Step::Room: {
        SyncBack b;
        b.what = SyncTell::Room;
        b.id = j.id;
        b.size = job.code ? 0 : job.durable;
        desk_.back(std::move(b));
        return;
    }
    case Step::Drain:
        draining_[j.area] = !job.code && job.more && job.count;
        if (!draining_[j.area] && !(job.more && !job.code && store(j.area)->drain_held()))
            gone_[j.area] = 0;
        if (draining_[j.area])
            add(Step::Drain, 0, j.area, store(j.area)->drain());
        return;
    case Step::Gone:
        if (job.more)
            gone_[j.area] += 3;
        return;
    case Step::Close:
        return;
    default:
        break;
    }
    if (!file_ || file_->id != j.id) {
        if (j.step == Step::Open && !job.code)
            add(Step::Close, j.id, j.area, store(j.area)->put_close(j.part, false));
        return;
    }
    if (j.step == Step::Check)
        return checked(j);
    if (j.step == Step::Open)
        return opened(j);
    if (j.step == Step::Dir) {
        if (job.code && job.code != proto::err::exists && file_->why.empty())
            file_->why = job.text;
        return;
    }
    if (job.code) {
        no(j.id, job.code, job.text, job.code == proto::err::badValue);
        drop();
        return;
    }
    if (j.step == Step::Data && !job.count) {
        no(j.id, proto::err::busy, "ended");
        drop();
        return;
    }
    back(j.step == Step::Data ? SyncTell::Wrote : SyncTell::Good, j.id, job.offset);
}

void SyncLand::clean()
{
    for (bool area : {false, true})
        if (WebCards* s = store(area); s && !s->drain_held() && !draining_[area] && gone_[area] >= (rest_ && !file_ ? 1 : kSyncGoneBatch)) {
            draining_[area] = true;
            add(Step::Drain, 0, area, s->drain());
        }
}

void SyncLand::land()
{
    if (!paths_.empty())
        o_.landed(std::exchange(paths_, {}));
}

void SyncLand::take(SyncPass p)
{
    if (p.what == SyncHand::Drop)
        todo_.erase(std::remove_if(todo_.begin(), todo_.end(),
                                   [&](const SyncPass& x) { return x.id == p.id && writes(x.what); }),
                    todo_.end());
    if (writes(p.what) && (still_ || !todo_.empty() || (p.what == SyncHand::Offer && file_)))
        todo_.push_back(std::move(p));
    else
        pass(std::move(p));
}

void SyncLand::tick(bool still)
{
    still_ = still;
    for (auto& [id, s] : seen_)
        if (!s.told && store(s.area)->holds() != s.holds) {
            s.told = true;
            back(SyncTell::Shut, id, 0);
        }
    for (SyncPass& p : std::exchange(todo_, {}))
        take(std::move(p));
    for (SyncPass& p : desk_.passed())
        take(std::move(p));
    while (!still_ && !later_.empty() && give(later_.front()))
        later_.pop_front();
    owned();
    named();
    lists();
    if (ended_ && owns_.empty() && later_.empty()) {
        ended_ = false;
        if (std::exchange(owned_, false) && o_.rested)
            o_.rested();
    }
    if (file_ && file_->copy && !store(file_->area)->copying()) {
        file_->copy = false;
        open();
    }
    while (!jobs_.empty() && jobs_.front().job->ready()) {
        Job j = std::move(jobs_.front());
        jobs_.pop_front();
        ready(j);
    }
    clean();
    const bool idle = !still_ && !file_ && jobs_.empty() && clock_ms(CLOCK_MONOTONIC) - landed_at_ >= kSyncLandMs;
    if (paths_.size() >= kSyncLandBatch || (rest_ && !file_) || idle)
        land();
    rest_ = rest_ && (file_ || gone_[0] || gone_[1]);
}

void SyncLand::stop()
{
    drop();
    naming_.reset();
    desk_.naming = false;
    for (auto& [id, s] : seen_)
        if (WebCards* w = store(s.area))
            w->close_stream(s.fd, s.rel);
    seen_.clear();
    for (Job& j : jobs_)
        if (j.step == Step::Look) {
            WebOpenJob& o = static_cast<WebOpenJob&>(*j.job);
            bool open;
            {
                std::lock_guard<std::mutex> l(o.mu);
                o.cancel = true;
                open = o.done && !o.code;
            }
            if (open)
                store(j.area)->close_stream(o.fd, j.rel);
        }
    jobs_.clear();
    todo_.clear();
    later_.clear();
    owns_.clear();
}

}
