#include "land.h"

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <sys/stat.h>
#include <utility>

#include "../lib/index.h"
#include "../link/proto.h"
#include "../web/upload.h"

namespace fd {

namespace {

std::string rel_of(bool area, const std::string& name) { return area ? kAreaPrefix + name : name; }

bool passes(uint8_t code, const std::string& text)
{
    return code == proto::err::noCard ||
           (code == proto::err::busy &&
            (text == "hold" || text == "mtp" || text == "card" || text == "cardfw" || text == "ended"));
}

bool writes(SyncHand h)
{
    return h == SyncHand::Room || h == SyncHand::Offer || h == SyncHand::Data || h == SyncHand::Mark ||
           h == SyncHand::End || h == SyncHand::Take || h == SyncHand::Want || h == SyncHand::Store;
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

bool SyncLand::give(const SyncPass& p)
{
    if (p.storage && o_.storage(p.area) != p.storage) {
        no(p.id, proto::err::noCard, "card changed");
        return true;
    }
    const auto& ask = p.what == SyncHand::Own ? o_.own : p.what == SyncHand::Take ? o_.take : o_.art;
    std::string why = ask ? "" : "not here";
    bool held = false;
    if (std::shared_ptr<Took> t = ask ? ask(p, why, held) : nullptr) {
        owned_ = owned_ || p.what == SyncHand::Own;
        owns_.push_back({p, std::move(t)});
        return true;
    }
    if (why.empty())
        return false;
    bool later = why == "changed" || why == "not written" || why == "trash full" || why == kSyncNotKept;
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

void SyncLand::end(const std::string& sha)
{
    File& f = *file_;
    WebOpReq q;
    q.op = proto::val::CARD_OP_KIND::trash;
    q.origin = WebOrigin::Tracks;
    q.paths = {f.put.path};
    q.busy = o_.busy();
    WebKeep k;
    k.mtime = f.put.mtime;
    k.after = [apply = o_.apply, storage = f.storage, e = f.entry](int64_t mtime) {
        LogEntry x = e;
        if (mtime >= 0)
            x.item.mtime = mtime;
        LogPut r = apply(storage, x);
        if (r != LogPut::Stored && r != LogPut::Older)
            fprintf(stderr, "funeos: sync entry of %s not stored: %d\n", x.item.name.c_str(), (int)r);
    };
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
    paths_.insert(paths_.end(), j.job->changed.begin(), j.job->changed.end());
    if (j.job->more)
        gone_[j.area] += 2;
    if (j.job->code)
        no(j.id, j.job->code, j.job->text, j.job->code == proto::err::badValue);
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
    if (paths_.size() >= kSyncLandBatch || (rest_ && !file_))
        land();
    rest_ = rest_ && (file_ || gone_[0] || gone_[1]);
}

void SyncLand::stop()
{
    drop();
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
