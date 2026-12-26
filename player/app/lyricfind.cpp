#include "lyricfind.h"

#include <algorithm>
#include <cstdio>
#include <sys/eventfd.h>
#include <unistd.h>

#include "../core/log.h"
#include "../ui/app.h"
#include "scrobsend.h"

namespace fd {

FindFacts find_facts(const App& app, const NetService* net, int64_t now, bool ring)
{
    FindFacts f;
    f.up = net && net->link_up() && !net->netoff();
    f.radio_ok = app.radio_possible() && !(net && net->netoff());
    f.storage = app.storage_shown();
    f.screen_on = app.screen_on();
    f.still = app.scrob_idle(now, 0);
    f.ring = ring;
    f.on = app.prefs().fetch_lyrics;
    f.wall = App::wall_known(app.link_wall()) ? app.link_wall() : 0;
    std::string key;
    if (app.link_card_key(key))
        f.card = std::move(key);
    f.snap = app.link_snapshot();
    return f;
}

LyricFind::Inbox::~Inbox()
{
    if (fd >= 0)
        ::close(fd);
}

LyricFind::LyricFind(const FindOptions& o) : o_(o), box_(std::make_shared<Inbox>())
{
    box_->fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
}

LyricFind::~LyricFind()
{
    drop();
    set_hold(false);
}

void LyricFind::drain()
{
    uint64_t v;
    if (box_ && box_->fd >= 0) {
        ssize_t r = read(box_->fd, &v, sizeof v);
        (void)r;
    }
}

void LyricFind::set_hold(bool on)
{
    if (held_ == on)
        return;
    held_ = on;
    if (o_.hold)
        o_.hold(on);
    if (o_.raise)
        o_.raise(on ? kScrobRingMs : 0);
}

void LyricFind::drop()
{
    if (req_ && o_.net)
        o_.net->cancel(req_);
    req_ = 0;
    job_ = 0;
    sink_.reset();
    reader_.reset();
}

void LyricFind::begin(Step s, FindState st)
{
    drop();
    step_ = s;
    view_.state = st;
    view_.seq++;
    from_ = -1;
    reasked_ = false;
    kick_ = true;
}

void LyricFind::end(FindState st)
{
    drop();
    kept_ = -1;
    set_hold(st == FindState::Found && held_ &&
             std::any_of(hits_.begin(), hits_.end(), [](const FindHit& h) { return h.text.empty(); }));
    step_ = Step::Idle;
    view_.state = st;
    view_.seq++;
    kick_ = true;
}

void LyricFind::search(uint32_t track, const std::string& title, const std::string& artist)
{
    hits_.clear();
    view_.rows.clear();
    track_ = track;
    title_ = title;
    artist_ = artist;
    snap_ = f_.snap;
    answered_ = false;
    begin(Step::Lrclib, FindState::Loading);
    log_info("funeos: lyric search started\n");
}

void LyricFind::pick(size_t row)
{
    if (row >= hits_.size() || step_ != Step::Idle || job_)
        return;
    at_ = row;
    if (!hits_[row].text.empty()) {
        view_.state = FindState::Saving;
        view_.seq++;
        kick_ = true;
        put(hits_[row]);
        return;
    }
    begin(Step::Text, FindState::Saving);
}

void LyricFind::stop()
{
    if (view_.state == FindState::Off)
        return;
    end(FindState::Off);
    hits_.clear();
    hits_.shrink_to_fit();
    view_.rows.clear();
    snap_.reset();
}

LrcJob LyricFind::job(LrcJob::Kind k)
{
    LrcJob j;
    j.kind = k;
    j.id = kFindJob | (++seq_ & (kFindJob - 1));
    j.fetch = true;
    j.snap = snap_;
    j.tracks = {track_};
    j.card = f_.card;
    j.wall = f_.wall;
    return j;
}

void LyricFind::put(const FindHit& h)
{
    LrcJob j = job(LrcJob::PutIfAbsent);
    j.src = FetchSrc::Hand;
    j.text = h.text;
    job_ = j.id;
    o_.art->lyrics(std::move(j));
}

void LyricFind::send(int64_t now)
{
    FindAsk a = step_ == Step::Lrclib    ? find_lrclib(o_.version, title_, artist_)
                : step_ == Step::Netease ? find_netease(o_.version, title_, artist_)
                                         : find_netease_text(o_.version, hits_[at_].id);
    long need = (long)((a.ask.req.body_cap + (uint64_t)kFetchTlsBytes + a.ask.parse) >> 10) + 1;
    if (o_.room && o_.room() < need) {
        if (now - from_ >= kFindLinkMs)
            lose(FindState::Failed);
        return;
    }
    HttpRequest r = std::move(a.ask.req);
    r.cls = NetClass::Api;
    r.prio = kPrioCatalog;
    r.max_idle_ms = kFetchConnIdleMs;
    r.total_ms = kFindRequestMs;
    r.log_hops = true;
    reader_ = std::move(a.reader);
    sink_ = std::make_shared<Body>();
    std::shared_ptr<Inbox> box = box_;
    req_ = o_.net->submit(std::move(r), sink_, [box](const NetDone& d) {
        {
            std::lock_guard<std::mutex> l(box->mu);
            box->done.push_back(d);
        }
        uint64_t one = 1;
        if (box->fd >= 0) {
            ssize_t n = ::write(box->fd, &one, sizeof one);
            (void)n;
        }
    });
}

void LyricFind::next(bool answered)
{
    answered_ = answered_ || answered;
    drop();
    kick_ = true;
    if (step_ == Step::Lrclib) {
        step_ = Step::Netease;
        return;
    }
    if (step_ == Step::Text) {
        end(answered ? FindState::Nothing : FindState::NoNetwork);
        return;
    }
    if (hits_.empty()) {
        end(answered_ ? FindState::Nothing : FindState::NoNetwork);
        return;
    }
    for (const FindHit& h : hits_)
        view_.rows.push_back({h.title, h.artist, h.ms});
    log_info("funeos: lyric search found %zu\n", hits_.size());
    end(FindState::Found);
}

void LyricFind::lose(FindState st)
{
    if (step_ == Step::Netease && !hits_.empty())
        next(false);
    else
        end(st);
}

void LyricFind::got(int64_t now, const NetDone& d)
{
    if (!req_ || d.id != req_)
        return;
    req_ = 0;
    std::shared_ptr<Body> sink = std::move(sink_);
    log_info("funeos: lyric search answer %s http %d, %llu bytes\n", net_result_name(d.result), d.resp.status,
             (unsigned long long)d.bytes);
    if (d.dated && !reasked_ && (!o_.net->clock().wants_sntp() || o_.net->time_waits(now - up_at_))) {
        reasked_ = true;
        return;
    }
    if (d.result != NetResult::Ok || d.over_cap || !status_ok(d.resp.status)) {
        next(false);
        return;
    }
    LrcJob j = job(LrcJob::Read);
    j.item = FetchKind::Lyrics;
    j.src = FetchSrc::Hand;
    j.reader = reader_;
    j.status = d.resp.status;
    j.data = std::move(sink->text);
    job_ = j.id;
    o_.art->lyrics(std::move(j));
}

void LyricFind::take_hits()
{
    for (FindHit& h : reader_->hits)
        hits_.push_back(std::move(h));
}

void LyricFind::lrc_done(const LrcDone& d)
{
    if (!job_ || d.id != job_)
        return;
    job_ = 0;
    kick_ = true;
    if (d.kind == LrcJob::PutIfAbsent) {
        bool has = d.code == LrcCode::Ok || d.code == LrcCode::Synced || d.code == LrcCode::Syllable;
        log_info("funeos: lyric search kept %d\n", (int)d.code);
        end(has                               ? FindState::Saved
            : d.code == LrcCode::NoSpace      ? FindState::CardFull
            : d.code == LrcCode::BadValue     ? FindState::Nothing
            : d.code == LrcCode::TooBig       ? FindState::Nothing
                                              : FindState::Failed);
        return;
    }
    if (d.code != LrcCode::Ok) {
        end(FindState::Failed);
        return;
    }
    if (d.read == FetchVerdict::Failed) {
        next(false);
        return;
    }
    if (reader_)
        take_hits();
    next(true);
}

void LyricFind::tick(int64_t now, const FindFacts& f)
{
    kick_ = false;
    f_ = f;
    bool can = f.on && !quiet_ && !f.card.empty() && o_.art && o_.art->lrc_ready() && !o_.art->fetch_stopped();
    if (can != view_.can) {
        view_.can = can;
        view_.seq++;
    }
    for (;;) {
        NetDone d;
        {
            std::lock_guard<std::mutex> l(box_->mu);
            if (box_->done.empty())
                break;
            d = std::move(box_->done.front());
            box_->done.pop_front();
        }
        got(now, d);
    }
    if (f.up && up_at_ < 0)
        up_at_ = now;
    else if (!f.up)
        up_at_ = -1;
    if (!f.up || f.ring)
        ring_from_ = -1;
    else if (ring_from_ < 0)
        ring_from_ = now;
    if (step_ == Step::Idle) {
        if (held_ && kept_ < 0)
            kept_ = now;
        if (held_ && (now - kept_ >= kFindKeepMs || quiet_ || !f.screen_on || f.storage || !f.radio_ok))
            set_hold(false);
        return;
    }
    if (from_ < 0)
        from_ = now;
    if (!f.screen_on) {
        stop();
        return;
    }
    if (quiet_ || f.storage || !f.radio_ok || !o_.net || !o_.net->up() || o_.net->down()) {
        end(FindState::NoNetwork);
        return;
    }
    if (!can || f.snap != snap_) {
        end(FindState::Failed);
        return;
    }
    if (step_ == Step::Lrclib && o_.art->fetch_room() == FetchRoom::Full) {
        end(FindState::CardFull);
        return;
    }
    set_hold(true);
    if (!f.up) {
        if (now - from_ >= kFindLinkMs)
            lose(FindState::NoNetwork);
        return;
    }
    if (now - from_ >= kFindAskMs) {
        next(false);
        return;
    }
    if (req_ || job_ || !f.still)
        return;
    if (!f.ring && now - ring_from_ < kScrobRingWaitMs)
        return;
    if (o_.net->time_waits(now - up_at_))
        return;
    send(now);
}

int64_t LyricFind::due(int64_t now) const
{
    if (step_ == Step::Idle)
        return held_ ? now + kFetchPollMs : -1;
    return now + kFetchPollMs / 4;
}

}
