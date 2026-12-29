#include "lyricfind.h"

#include <algorithm>

#include "../core/log.h"
#include "../ui/app.h"

namespace fd {

FindFacts find_facts(const App& app, const NetService* net, int64_t now, bool ring)
{
    FindFacts f;
    static_cast<HandFacts&>(f) = hand_facts(app, net, now, ring);
    f.on = app.prefs().fetch_lyrics;
    f.wall = App::wall_known(app.link_wall()) ? app.link_wall() : 0;
    std::string key;
    if (app.link_fetch_key(key))
        f.card = std::move(key);
    f.snap = app.link_snapshot();
    return f;
}

void LyricFind::drop()
{
    net_.drop();
    job_ = 0;
    reader_.reset();
}

void LyricFind::begin(Step s, FindState st)
{
    drop();
    step_ = s;
    view_.state = st;
    view_.seq++;
    net_.begin();
    kick_ = true;
}

void LyricFind::end(FindState st)
{
    drop();
    net_.keep(st == FindState::Found && net_.held() &&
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
    uint64_t bytes = a.ask.req.body_cap + a.ask.parse;
    switch (net_.send(now, std::move(a.ask.req), std::make_shared<Body>(), bytes)) {
    case HandNet::Go::Ready:
        reader_ = std::move(a.reader);
        return;
    case HandNet::Go::NoRoom:
        lose(FindState::Failed);
        return;
    default:
        return;
    }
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

void LyricFind::got(const NetDone& d, Body& b)
{
    if (d.result != NetResult::Ok || d.over_cap || !status_ok(d.resp.status)) {
        next(false);
        return;
    }
    LrcJob j = job(LrcJob::Read);
    j.item = FetchKind::Lyrics;
    j.src = FetchSrc::Hand;
    j.reader = reader_;
    j.status = d.resp.status;
    j.data = std::move(b.text);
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
        FindState full = f_.card == kFetchArea ? FindState::AreaFull : FindState::CardFull;
        log_info("funeos: lyric search kept %d\n", (int)d.code);
        end(has                               ? FindState::Saved
            : d.code == LrcCode::NoSpace      ? full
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
    bool area = f.card == kFetchArea;
    bool can = f.on && !net_.quiet() && !f.card.empty() && o_.art && o_.art->lrc_ready(area) &&
               !o_.art->fetch_stopped(area);
    if (can != view_.can) {
        view_.can = can;
        view_.seq++;
    }
    NetDone d;
    std::shared_ptr<NetSink> sink;
    while (net_.take(now, d, sink))
        got(d, static_cast<Body&>(*sink));
    net_.seen(now, f);
    if (step_ == Step::Idle) {
        net_.rest(now, f);
        return;
    }
    if (!f.screen_on) {
        stop();
        return;
    }
    if (net_.off(f)) {
        end(FindState::NoNetwork);
        return;
    }
    if (!can || f.snap != snap_) {
        end(FindState::Failed);
        return;
    }
    if (step_ == Step::Lrclib && o_.art->fetch_room(area) == FetchRoom::Full) {
        end(area ? FindState::AreaFull : FindState::CardFull);
        return;
    }
    switch (net_.ready(now, f, job_ != 0)) {
    case HandNet::Go::NoLink:
        lose(FindState::NoNetwork);
        return;
    case HandNet::Go::Late:
        next(false);
        return;
    case HandNet::Go::Ready:
        send(now);
        return;
    default:
        return;
    }
}

int64_t LyricFind::due(int64_t now) const
{
    if (step_ == Step::Idle)
        return net_.held() ? now + kFetchPollMs : -1;
    return now + kFetchPollMs / 4;
}

}
