#include "tagjob.h"

#include <algorithm>
#include <mutex>
#include <time.h>

#include "cards.h"
#include "persist.h"

namespace fd {

namespace {

constexpr int64_t kTurnMs = 250, kAgainMs = 3000;

int64_t now_ms()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

}

struct TagJob::Run {
    std::mutex mu;
    TagView v;
    std::vector<std::string> open, paths;
    bool low = false, stop = false;
    int64_t waited = 0;

    Persist* p = nullptr;
    TagPlan plan;
    std::vector<size_t> order;
    std::vector<bool> again;
    size_t i = 0;
    std::unique_ptr<TagSave> s;
    bool asked = false, shut = false;

    const TagAsk& song() const { return plan.songs[order[i]]; }
    bool holding() const { return !plan.area && p->holding(); }
    bool written() const { return s && s->song_written(); }
    void keep_shut(bool on)
    {
        if (shut != on && plan.shut)
            plan.shut(plan.root + "/" + song().rel, on);
        shut = on;
    }
    bool stopping()
    {
        std::lock_guard<std::mutex> l(mu);
        return stop;
    }
    bool busy()
    {
        std::lock_guard<std::mutex> l(mu);
        return std::find(open.begin(), open.end(), song().rel) != open.end();
    }
    bool weak()
    {
        std::lock_guard<std::mutex> l(mu);
        return low;
    }
    void count(uint32_t TagView::* n)
    {
        std::lock_guard<std::mutex> l(mu);
        v.*n += 1;
    }
    void show()
    {
        std::lock_guard<std::mutex> l(mu);
        v.at = std::min<uint32_t>(v.of, v.saved + v.same + v.playing + v.low + v.no_place + v.changed + v.full + v.unfinished +
                                            v.failed);
        v.done = s ? s->done() : 0;
        v.total = s ? s->total() : 0;
        v.writing = s && s->song_open() ? song().rel : std::string();
    }
    void ended(bool cut, bool stopped)
    {
        {
            std::lock_guard<std::mutex> l(mu);
            v.on = v.waits = false;
            v.writing.clear();
            v.cut = cut;
            v.stopped = stopped;
        }
        if (plan.wake)
            plan.wake();
    }
    bool held()
    {
        if (weak()) {
            count(&TagView::low);
        } else if (!s->moves() || !busy()) {
            return false;
        } else if (again[order[i]]) {
            count(&TagView::playing);
        } else {
            again[order[i]] = true;
            order.push_back(order[i]);
        }
        return true;
    }
    void leave()
    {
        if (s)
            s->leave();
        s.reset();
        if (i < order.size())
            keep_shut(false);
        ended(true, false);
    }
    void next()
    {
        s.reset();
        asked = false;
        keep_shut(false);
        i++;
    }
    void took(TagSaved t)
    {
        static constexpr uint32_t TagView::* kCount[] = {nullptr,
                                                         &TagView::saved,
                                                         &TagView::same,
                                                         &TagView::no_place,
                                                         &TagView::changed,
                                                         &TagView::full,
                                                         &TagView::unfinished,
                                                         &TagView::failed};
        count(kCount[(int)t]);
        if (t == TagSaved::Done && plan.saved)
            plan.saved(song().rel, s->crc());
        if (t == TagSaved::Done || t == TagSaved::Failed || t == TagSaved::Unfinished) {
            std::lock_guard<std::mutex> l(mu);
            paths.push_back(plan.root + "/" + song().rel);
        }
    }
};

static void tag_turn(const std::shared_ptr<TagJob::Run>& r, bool gated);

static void tag_call(const std::shared_ptr<TagJob::Run>& r, bool gated)
{
    r->p->call(
        r->plan.root + (gated ? "/" : "/" + std::string(kCardDir) + "/" + kTagDir), [r, gated] { tag_turn(r, gated); },
        [r, gated] {
            if (gated && !r->holding()) {
                if (!r->written()) {
                    r->keep_shut(false);
                    r->asked = false;
                }
                std::lock_guard<std::mutex> l(r->mu);
                r->v.waits = true;
                r->waited = now_ms();
                return;
            }
            r->leave();
        },
        gated, gated ? SongUse::Change : SongUse::None);
}

static void tag_turn(const std::shared_ptr<TagJob::Run>& r, bool gated)
{
    for (int64_t t0 = now_ms();;) {
        bool open = r->s && r->s->song_open();
        if (r->p->ending()) {
            r->leave();
            return;
        }
        if (!r->written() && (r->stopping() || r->i >= r->order.size())) {
            bool stopped = r->i < r->order.size();
            r->s.reset();
            if (stopped)
                r->keep_shut(false);
            r->show();
            r->ended(false, stopped);
            return;
        }
        if (open && !r->asked) {
            r->asked = true;
            r->keep_shut(r->s->moves());
            if (r->held()) {
                r->next();
                continue;
            }
            r->show();
        }
        bool turn = now_ms() - t0 >= kTurnMs && (!gated || r->p->queued() > 1);
        if (gated != open || turn || r->holding()) {
            r->show();
            if (r->plan.wake)
                r->plan.wake();
            tag_call(r, open);
            return;
        }
        TagSaved t;
        if (r->s) {
            t = r->s->step();
        } else {
            if (r->plan.card && !r->plan.card()) {
                r->ended(true, false);
                return;
            }
            r->s = std::make_unique<TagSave>();
            t = r->s->start(r->plan.root, r->song());
            if (t == TagSaved::More && r->held()) {
                r->next();
                continue;
            }
        }
        if (t == TagSaved::More)
            continue;
        r->took(t);
        bool left = r->s->left();
        r->next();
        if (left) {
            r->show();
            r->ended(true, false);
            return;
        }
        if (t == TagSaved::Full) {
            std::lock_guard<std::mutex> l(r->mu);
            r->stop = true;
        }
    }
}

TagJob::~TagJob() { stop(); }

bool TagJob::start(Persist& p, TagPlan plan, std::vector<std::string> open, bool low)
{
    if (on() || plan.songs.empty())
        return false;
    r_ = std::make_shared<Run>();
    r_->p = &p;
    r_->open = std::move(open);
    r_->low = low;
    for (size_t k = 0; k < plan.songs.size(); k++)
        r_->order.push_back(k);
    r_->again.resize(plan.songs.size());
    r_->v.on = true;
    r_->v.of = (uint32_t)plan.songs.size();
    r_->plan = std::move(plan);
    tag_call(r_, false);
    return true;
}

void TagJob::facts(std::vector<std::string> open, bool low)
{
    if (!r_)
        return;
    std::lock_guard<std::mutex> l(r_->mu);
    r_->open = std::move(open);
    r_->low = low;
}

void TagJob::stop()
{
    if (!r_)
        return;
    std::lock_guard<std::mutex> l(r_->mu);
    r_->stop = true;
}

void TagJob::again(bool now)
{
    if (!r_)
        return;
    bool drop;
    {
        std::lock_guard<std::mutex> l(r_->mu);
        drop = r_->v.waits && r_->stop && !r_->written();
        if (!r_->v.waits || (!now && !drop && now_ms() - r_->waited < kAgainMs))
            return;
        r_->v.waits = false;
    }
    tag_call(r_, !drop);
}

bool TagJob::on() const { return view().on; }

TagView TagJob::view() const
{
    if (!r_)
        return {};
    std::lock_guard<std::mutex> l(r_->mu);
    return r_->v;
}

std::vector<std::string> TagJob::take_paths()
{
    std::vector<std::string> out;
    if (r_) {
        std::lock_guard<std::mutex> l(r_->mu);
        out.swap(r_->paths);
    }
    return out;
}

struct TagLook::Run {
    std::mutex mu;
    bool stop = false, ended = false, cut = false;
    std::vector<TagForm> out;
    Persist* p = nullptr;
    std::string root;
    bool area = false;
    std::vector<std::string> rels;
    size_t i = 0;
    std::function<void()> wake;

    void end(bool lost)
    {
        {
            std::lock_guard<std::mutex> l(mu);
            ended = true;
            cut = lost;
        }
        if (wake)
            wake();
    }
};

void TagLook::call(const std::shared_ptr<Run>& r)
{
    r->p->call(r->root + "/" + kCardDir + "/" + kTagDir, [r] { turn(r); }, [r] { r->end(true); }, false, SongUse::Open);
}

void TagLook::turn(const std::shared_ptr<Run>& r)
{
    for (int64_t t0 = now_ms(); r->i < r->rels.size(); r->i++) {
        {
            std::lock_guard<std::mutex> l(r->mu);
            if (r->stop)
                return;
        }
        if (r->p->ending())
            return r->end(true);
        if (now_ms() - t0 >= kTurnMs || (!r->area && r->p->holding()))
            return call(r);
        TagForm f = tag_form(r->root, r->rels[r->i]);
        std::lock_guard<std::mutex> l(r->mu);
        r->out.push_back(std::move(f));
    }
    r->end(false);
}

bool TagLook::start(Persist& p, const std::string& root, bool area, std::vector<std::string> rels,
                    std::function<void()> wake)
{
    stop();
    if (rels.empty())
        return false;
    r_ = std::make_shared<Run>();
    r_->p = &p;
    r_->root = root;
    r_->area = area;
    r_->rels = std::move(rels);
    r_->wake = std::move(wake);
    call(r_);
    return true;
}

void TagLook::stop()
{
    if (!r_)
        return;
    {
        std::lock_guard<std::mutex> l(r_->mu);
        r_->stop = true;
    }
    r_.reset();
}

bool TagLook::take(std::vector<TagForm>& out, bool& cut)
{
    if (!r_)
        return false;
    {
        std::lock_guard<std::mutex> l(r_->mu);
        if (!r_->ended)
            return false;
        out.swap(r_->out);
        cut = r_->cut;
    }
    r_.reset();
    return true;
}

}
