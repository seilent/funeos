#include "updfetch.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <mutex>
#include <utility>

#include "../board/board.h"
#include "../core/logevent.h"
#include "../lib/art.h"
#include "../lib/hex.h"
#include "../sig/sig.h"
#include "../sys/sys.h"
#include "../ui/app.h"
#include "fetch.h"

namespace fd {

namespace {

constexpr const char* kUpdHost = "funeos.com";
constexpr const char* kUpdList = "https://funeos.com/player/index.json";
constexpr const char* kUpdFw = "https://funeos.com/fw/";
constexpr size_t kUpdChunk = 64u << 10, kUpdQueue = 256u << 10;
constexpr uint64_t kUpdListRoom = 512u << 10, kUpdLoadRoom = kUpdQueue + 2 * kUpdChunk;
constexpr int64_t kUpdGapsMs[] = {2000, 5000, 10000, 20000, 40000, 60000};
constexpr bool kUpdCard = !upd_in(UpdFrom::Net);

const char* upd_why_name(UpdWhy w)
{
    static constexpr const char* kNames[] = {
        "none",    "up to date", "stopped", "closed",  "no wifi",        "no network",    "server",
        "list",    "signature",  "older",   "battery", "no space",       "no card",       "storage",
        "taken",   "held",       "other",   "memory",  "write",          "mismatch",
    };
    static_assert(std::size(kNames) == (size_t)UpdWhy::Mismatch + 1);
    return kNames[(size_t)w];
}

class UpdText : public NetSink {
public:
    void put(const uint8_t* p, size_t n) override { text.append((const char*)p, n); }
    std::string text;
};

std::string upd_url(const std::string& version) { return kUpdFw + version + "/" + board::kUpdateFile; }

UpdWhy upd_net_why(const NetDone& d) { return d.resp.status >= 300 || d.over_cap ? UpdWhy::Server : UpdWhy::NoNetwork; }

}

class UpdSink : public NetSink, public std::enable_shared_from_this<UpdSink> {
public:
    UpdSink(ArtService* art, NetService* net, uint32_t id, uint32_t from, uint32_t size)
        : art_(art), net_(net), id_(id), from_(from), size_(size), at_(from)
    {
    }

    void head(const HttpResponse& r) override
    {
        ok_ = r.status == (from_ ? 206 : 200);
        if (ok_ && ((r.length >= 0 && (uint64_t)r.length != size_ - from_) ||
                    (r.range_total >= 0 && (uint64_t)r.range_total != size_))) {
            ok_ = false;
            bad_ = true;
        }
    }

    size_t room() override
    {
        std::lock_guard<std::mutex> l(put_mu_);
        size_t q = on_ ? queued_.load() + buf_.size() : 0;
        return q >= kUpdQueue ? 0 : kUpdQueue - q;
    }

    void put(const uint8_t* p, size_t n) override
    {
        std::lock_guard<std::mutex> l(put_mu_);
        if (!on_ || !ok_)
            return;
        if (n > size_ - from_ - got_.load()) {
            on_ = false;
            bad_ = true;
            return;
        }
        buf_.insert(buf_.end(), p, p + n);
        got_ += (uint32_t)n;
        if (buf_.size() >= kUpdChunk)
            flush();
    }

    void finish()
    {
        {
            std::lock_guard<std::mutex> l(put_mu_);
            if (on_)
                flush();
        }
        cut();
    }

    void cut()
    {
        {
            std::lock_guard<std::mutex> l(put_mu_);
            on_ = false;
            std::vector<uint8_t>().swap(buf_);
        }
        std::lock_guard<std::mutex> l(net_mu_);
        net_ = nullptr;
    }

    uint32_t got() const { return got_.load(); }
    bool bad() const { return bad_.load(); }

private:
    void flush()
    {
        if (buf_.empty())
            return;
        UpdJob j;
        j.kind = UpdJob::Data;
        j.from = UpdFrom::Net;
        j.id = id_;
        j.offset = at_;
        size_t n = buf_.size();
        at_ += (uint32_t)n;
        j.bytes.swap(buf_);
        queued_ += n;
        j.held = std::shared_ptr<void>(nullptr, [s = shared_from_this(), n](void*) { s->took(n); });
        art_->update(std::move(j));
    }

    void took(size_t n)
    {
        size_t was = queued_.fetch_sub(n);
        if (was <= kUpdQueue / 2 || was - n > kUpdQueue / 2)
            return;
        std::lock_guard<std::mutex> l(net_mu_);
        if (net_)
            net_->poke();
    }

    ArtService* art_;
    NetService* net_;
    const uint32_t id_, from_, size_;
    uint32_t at_;
    std::mutex put_mu_, net_mu_;
    std::vector<uint8_t> buf_;
    std::atomic<size_t> queued_{0};
    std::atomic<uint32_t> got_{0};
    std::atomic<bool> bad_{false};
    bool on_ = true, ok_ = false;
};

UpdFacts upd_facts(const App& app, const NetService* net, const Sys* sys, int64_t now, bool ring)
{
    UpdFacts f;
    f.hand = hand_facts(app, net, now, ring);
    f.battery = app.link_battery_ok();
    f.card = sys && sys->sd_state() == SdState::Mounted;
    f.format = sys && sys->formatting();
    return f;
}

UpdFetch::UpdFetch(const UpdFetchOptions& o)
    : art_(o.art), service_(o.net), open_(o.open), left_(o.left), ready_(o.ready), looked_(o.looked),
      net_("update", o), day_s_(o.looked_s)
{
}

UpdFetch::~UpdFetch() { quit(); }

void UpdFetch::drop_sink()
{
    if (sink_)
        sink_->cut();
    sink_.reset();
    seen_ = 0;
}

void UpdFetch::quit()
{
    if (day_)
        day_drop(true);
    drop_sink();
    net_.begin();
    net_.keep(false);
    ask_ = 0;
    step_ = Step::None;
}

void UpdFetch::to(Step s, UpdPhase p, UpdWhy w, int64_t now)
{
    step_ = s;
    if (day_ && p != UpdPhase::Newer) {
        kick_ = true;
        return;
    }
    if (p != view_.phase)
        from_ = now;
    view_.phase = p;
    view_.why = w;
    kick_ = true;
}

void UpdFetch::end(UpdPhase p, UpdWhy w, int64_t now)
{
    bool load = step_ >= Step::Begin;
    drop_sink();
    net_.begin();
    net_.keep(false);
    ask_ = 0;
    if (load) {
        UpdJob j;
        j.kind = UpdJob::Leave;
        j.from = UpdFrom::Net;
        art_->update(std::move(j));
        log_event("funeos: update download %s stopped at %llu of %llu bytes, %s\n", row_.version.c_str(),
                  (unsigned long long)view_.done, (unsigned long long)row_.size, upd_why_name(w));
    } else {
        log_event("funeos: update look ended, %s\n", upd_why_name(w));
        if (day_) {
            day_done(p, w, now);
            return;
        }
        if (w == UpdWhy::UpToDate)
            day_done(p, w, now);
        row_ = FeedRow();
        sig_.clear();
    }
    to(Step::None, p, w, now);
}

void UpdFetch::newer(int64_t now)
{
    net_.keep(false);
    view_.version = row_.version;
    view_.notes = row_.notes;
    view_.player = player_;
    view_.size = row_.size;
    log_event("funeos: update look, %s is out, %llu bytes\n", row_.version.c_str(), (unsigned long long)row_.size);
    day_done(UpdPhase::Newer, UpdWhy::None, now);
    to(Step::None, UpdPhase::Newer, UpdWhy::None, now);
}

void UpdFetch::day_drop(bool back)
{
    day_ = false;
    if (back) {
        row_ = std::move(old_row_);
        sig_ = std::move(old_sig_);
        low_ = old_low_;
    }
    old_row_ = FeedRow();
    old_sig_.clear();
}

void UpdFetch::day_done(UpdPhase p, UpdWhy w, int64_t now)
{
    bool told = p == UpdPhase::Newer || w == UpdWhy::UpToDate || w == UpdWhy::Server || w == UpdWhy::List ||
                w == UpdWhy::Signature;
    if (told && service_->clock().tls_known()) {
        day_s_ = service_->clock().tls_now();
        if (looked_)
            looked_(day_s_);
    }
    day_at_ = now + kUpdDayAgainMs;
    if (!day_)
        return;
    day_drop(p != UpdPhase::Newer && w != UpdWhy::UpToDate);
    if (w == UpdWhy::UpToDate) {
        view_ = UpdView();
        row_ = FeedRow();
        sig_.clear();
    }
    if (p != UpdPhase::Newer)
        step_ = Step::None;
    kick_ = true;
}

void UpdFetch::pause(UpdWhy w, int64_t now)
{
    int64_t gap = kUpdGapsMs[std::min(tries_, std::size(kUpdGapsMs) - 1)];
    tries_++;
    drop_sink();
    net_.begin();
    ask_ = 0;
    next_at_ = now + gap;
    last_ = w;
    if (gap >= kUpdKeepMs)
        net_.keep(false);
    log_event("funeos: update download %s waits %d s at %llu bytes, %s\n", row_.version.c_str(), (int)(gap / 1000),
              (unsigned long long)view_.done, upd_why_name(w));
    to(Step::Pause, UpdPhase::Waiting, w, now);
}

bool UpdFetch::look_from(int64_t now, uint32_t above, bool low)
{
    if (busy() || !open_)
        return false;
    if (day_) {
        old_row_ = std::move(row_);
        old_sig_ = std::move(sig_);
        old_low_ = low_;
    } else {
        view_ = UpdView();
    }
    row_ = FeedRow();
    sig_.clear();
    above_ = above;
    low_ = low;
    net_.begin();
    to(Step::List, UpdPhase::Looking, UpdWhy::None, now);
    return true;
}

bool UpdFetch::look(int64_t now)
{
    if (day_) {
        day_drop(false);
        view_ = UpdView();
        to(step_, UpdPhase::Looking, UpdWhy::None, now);
        return true;
    }
    uint32_t floor = art_->update_floor();
    if (!busy() && !open_)
        to(Step::None, UpdPhase::Failed, UpdWhy::Closed, now);
    return look_from(now, floor ? floor - 1 : 0, false);
}

void UpdFetch::look_day(int64_t now)
{
    if (day_at_ < 0)
        day_at_ = now + kUpdDayWaitMs;
    if (now < day_at_ || busy() || !open_)
        return;
    day_at_ = now + kUpdDayWaitMs;
    if (!service_->clock().tls_known())
        return;
    int64_t t = service_->clock().tls_now();
    if (t < day_s_) {
        day_s_ = t;
        if (looked_)
            looked_(t);
    }
    if (day_s_ > 0 && t - day_s_ < kUpdDayS)
        return;
    uint32_t floor = art_->update_floor();
#if FD_DEVCTL
    if (!floor && !day_dev_)
        return;
#endif
    log_event("funeos: update look of the day\n");
    day_ = true;
    look_from(now, floor ? floor - 1 : 0, false);
}

#if FD_DEVCTL
bool UpdFetch::look_above(int64_t now, uint32_t above) { return look_from(now, above, true); }

std::string UpdFetch::note() const
{
    static constexpr const char* kPhases[] = {"idle",    "looking",  "newer", "downloading",
                                              "waiting", "checking", "done",  "failed"};
    static_assert(std::size(kPhases) == (size_t)UpdPhase::Failed + 1);
    char b[320];
    snprintf(b, sizeof b,
             "phase %s version %s seq %u size %llu done %llu percent %d waited %d retry %d need %llu hold %d why %s",
             kPhases[(size_t)view_.phase], view_.version.empty() ? "-" : view_.version.c_str(), row_.seq,
             (unsigned long long)view_.size, (unsigned long long)view_.done, view_.percent, view_.waited_s,
             view_.retry_s, (unsigned long long)view_.need, (int)holding(), upd_why_name(view_.why));
    return b;
}
#endif

bool UpdFetch::start(int64_t now)
{
    const bool cut = day_;
    if (cut) {
        net_.begin();
        ask_ = 0;
        step_ = Step::None;
        day_drop(true);
    }
    if (busy() || sig_.empty()) {
        if (cut)
            net_.keep(false);
        return false;
    }
    off_ = best_ = 0;
    tries_ = 0;
    moved_at_ = begun_ = now;
    last_ = UpdWhy::NoNetwork;
    view_.done = view_.need = 0;
    view_.percent = 0;
    net_.begin();
    net_.keep(true);
    log_event("funeos: update download %s started, %llu bytes\n", row_.version.c_str(), (unsigned long long)row_.size);
    to(Step::Begin, UpdPhase::Downloading, UpdWhy::None, now);
    return true;
}

bool UpdFetch::stop(int64_t now)
{
    if (!busy() || step_ == Step::End)
        return false;
    end(step_ >= Step::Begin ? UpdPhase::Newer : UpdPhase::Idle, UpdWhy::Stopped, now);
    return true;
}

void UpdFetch::refused(const UpdDone& d, const UpdFacts& f, int64_t now)
{
    bool card = kUpdCard && !f.card;
    switch (d.code) {
    case UpdCode::NoSpace:
        view_.need = d.need ? d.need : row_.size - std::min(view_.done, row_.size);
        end(UpdPhase::Failed, UpdWhy::NoSpace, now);
        return;
    case UpdCode::ReadOnly:
    case UpdCode::WriteError:
        end(UpdPhase::Failed, card ? UpdWhy::NoCard : UpdWhy::Write, now);
        return;
    case UpdCode::Older:
        end(UpdPhase::Failed, UpdWhy::Older, now);
        return;
    case UpdCode::Other:
        end(UpdPhase::Failed, UpdWhy::Other, now);
        return;
    case UpdCode::Signature:
        end(UpdPhase::Failed, d.kind == UpdJob::End ? UpdWhy::Mismatch : UpdWhy::Signature, now);
        return;
    default:
        break;
    }
    if (d.taken)
        end(UpdPhase::Failed, UpdWhy::Taken, now);
    else
        pause(UpdWhy::Held, now);
}

void UpdFetch::stored(const UpdDone& d, const UpdFacts& f, int64_t now)
{
    if (!ask_ || (d.id && d.id != ask_))
        return;
    if (d.kind == UpdJob::Notice) {
        if (step_ != Step::Verify)
            return;
        ask_ = 0;
        if (d.code != UpdCode::Ok) {
            end(UpdPhase::Failed,
                d.code == UpdCode::Signature ? UpdWhy::Signature
                : kUpdCard && !f.card        ? UpdWhy::NoCard
                                             : UpdWhy::Held,
                now);
            return;
        }
        net_.begin();
        newer(now);
        return;
    }
    if (d.kind == UpdJob::Data) {
        if (step_ == Step::Ask || step_ == Step::Load || step_ == Step::End)
            refused(d, f, now);
        return;
    }
    if (d.kind == UpdJob::Begin && step_ == Step::Begin) {
        if (d.code == UpdCode::Busy && d.copy) {
            ask_ = 0;
            moved_at_ = now;
            return;
        }
        if (d.code != UpdCode::Ok) {
            refused(d, f, now);
            return;
        }
        off_ = d.offset;
        view_.done = off_;
        if (off_ > best_) {
            best_ = off_;
            moved_at_ = now;
        }
        if (off_ == row_.size)
            check(now);
        else
            to(Step::Ask, UpdPhase::Downloading, UpdWhy::None, now);
        return;
    }
    if (d.kind != UpdJob::End || step_ != Step::End)
        return;
    if (d.code != UpdCode::Ok) {
        refused(d, f, now);
        return;
    }
    net_.begin();
    net_.keep(false);
    ask_ = 0;
    log_event("funeos: update download %s done, %llu bytes in %lld ms\n", row_.version.c_str(),
              (unsigned long long)row_.size, (long long)(now - begun_));
    to(Step::None, UpdPhase::Done, UpdWhy::None, now);
    if (ready_)
        ready_(d);
}

void UpdFetch::check(int64_t now)
{
    UpdJob j;
    j.kind = UpdJob::End;
    j.from = UpdFrom::Net;
    j.id = ask_;
    to(Step::End, UpdPhase::Checking, UpdWhy::None, now);
    art_->update(std::move(j));
}

void UpdFetch::got_list(const std::string& text, int64_t now)
{
    FeedList list;
    std::string why = feed_parse(text, false, list);
    if (!why.empty()) {
        log_event("funeos: update list not read: %s\n", why.c_str());
        end(UpdPhase::Failed, UpdWhy::List, now);
        return;
    }
    const FeedRow* r = feed_pick(list, board::kName, above_, left_ ? left_() : 0);
    if (!r) {
        end(UpdPhase::Idle, UpdWhy::UpToDate, now);
        return;
    }
    if (!r->size || r->size > UINT32_MAX || !r->sig_size || r->sig_size > sig::kFwStatementMax) {
        end(UpdPhase::Failed, UpdWhy::List, now);
        return;
    }
    row_ = *r;
    row_.notes.clear();
    std::vector<const FeedRow*> since;
    for (const FeedRow& x : list.release)
        if (x.board == board::kName && x.seq > sig::running_seq() && x.seq <= r->seq)
            since.push_back(&x);
    std::sort(since.begin(), since.end(), [](const FeedRow* a, const FeedRow* b) { return a->seq > b->seq; });
    player_.clear();
    for (const FeedRow* x : since) {
        if (!x->image)
            player_.push_back(x->version);
        for (const std::string& l : x->notes)
            row_.notes.push_back(x->version + " " + l);
    }
    net_.begin();
    if (day_ && !old_sig_.empty() && old_row_.version == row_.version && old_row_.sig_sha == row_.sig_sha &&
        old_row_.sha == row_.sha && old_row_.size == row_.size) {
        sig_ = old_sig_;
        newer(now);
        return;
    }
    if (!row_.sig.empty()) {
        log_event("funeos: update look, signature of %s from the list\n", row_.version.c_str());
        got_sig(row_.sig, now);
        return;
    }
    to(Step::Sig, UpdPhase::Looking, UpdWhy::None, now);
}

void UpdFetch::got_sig(const std::string& text, int64_t now)
{
    uint8_t h[sig::kShaLen];
    sig::sha256(text.data(), text.size(), h);
    UpdJob j;
    j.kind = UpdJob::Notice;
    j.from = UpdFrom::Net;
    sig::FwStatement& st = j.notice.st;
    if (text.size() != row_.sig_size || hex_str(h, sizeof h) != row_.sig_sha ||
        !sig::parse_fw((const uint8_t*)text.data(), text.size(), st) ||
        sig::check_fw(st, board::kName, row_.size) != sig::FwCheck::Ok || st.version != row_.version ||
        st.seq != row_.seq || hex_str(st.sha, sizeof st.sha) != row_.sha) {
        end(UpdPhase::Failed, UpdWhy::Signature, now);
        return;
    }
    sig_ = text;
    j.id = ask_ = ++ids_;
    to(Step::Verify, UpdPhase::Looking, UpdWhy::None, now);
    art_->update(std::move(j));
}

void UpdFetch::got_part(const NetDone& d, int64_t now)
{
    if (!sink_)
        return;
    sink_->finish();
    uint32_t n = sink_->got();
    bool bad = sink_->bad();
    sink_.reset();
    seen_ = 0;
    int s = d.resp.status;
    bool whole = off_ && s == 200;
    off_ += n;
    view_.done = off_;
    if (n) {
        moved_at_ = now;
        tries_ = 0;
        best_ = std::max(best_, off_);
    }
    if (whole)
        end(UpdPhase::Failed, UpdWhy::Server, now);
    else if (bad || (d.over_cap && s < 300))
        end(UpdPhase::Failed, UpdWhy::Mismatch, now);
    else if (d.result == NetResult::Ok && status_ok(s) && off_ == row_.size)
        check(now);
    else if (s >= 300 && s < 500 && s != 408 && s != 429)
        end(UpdPhase::Failed, UpdWhy::Server, now);
    else
        pause(upd_net_why(d), now);
}

void UpdFetch::got(const NetDone& d, NetSink& sink, int64_t now)
{
    if (step_ == Step::Load) {
        got_part(d, now);
        return;
    }
    if (step_ != Step::List && step_ != Step::Sig)
        return;
    if (d.result != NetResult::Ok || !status_ok(d.resp.status)) {
        end(UpdPhase::Failed, upd_net_why(d), now);
        return;
    }
    const std::string& text = static_cast<UpdText&>(sink).text;
    if (step_ == Step::List)
        got_list(text, now);
    else
        got_sig(text, now);
}

void UpdFetch::guard(const UpdFacts& f, int64_t now)
{
    if (!busy() || step_ == Step::End)
        return;
    bool load = step_ >= Step::Begin, late = load && now - moved_at_ >= kUpdGiveUpMs;
    UpdWhy w = f.hand.storage || (load && kUpdCard && f.format) ? UpdWhy::Storage
               : net_.off(f.hand) || (day_ && !f.hand.up)       ? UpdWhy::NoWifi
               : day_ && !f.awake                               ? UpdWhy::Stopped
               : load && !f.battery                             ? UpdWhy::Battery
               : load && kUpdCard && !f.card                    ? UpdWhy::NoCard
               : late                                           ? last_
                                                                : UpdWhy::None;
    if (w != UpdWhy::None)
        end(UpdPhase::Failed, w, now);
}

void UpdFetch::step_text(const UpdFacts& f, int64_t now)
{
    switch (net_.ready(now, f.hand)) {
    case HandNet::Go::Ready:
        break;
    case HandNet::Go::NoLink:
    case HandNet::Go::Late:
        end(UpdPhase::Failed, UpdWhy::NoNetwork, now);
        return;
    default:
        return;
    }
    bool list = step_ == Step::List;
    HttpRequest r;
    r.url = list ? std::string(kUpdList) : upd_url(row_.version) + ".sig";
    r.hosts = {kUpdHost};
    r.same_host = true;
    r.body_cap = list ? kListMax : sig::kFwStatementMax;
    if (net_.send(now, std::move(r), std::make_shared<UpdText>(), list ? kUpdListRoom : sig::kFwStatementMax) ==
        HandNet::Go::NoRoom)
        end(UpdPhase::Failed, UpdWhy::Memory, now);
}

void UpdFetch::step_begin(int64_t now)
{
    if (ask_)
        return;
    if (art_->update_held()) {
        if (view_.phase != UpdPhase::Waiting)
            to(Step::Begin, UpdPhase::Waiting, UpdWhy::Held, now);
        last_ = UpdWhy::Held;
        return;
    }
    if (art_->copying()) {
        moved_at_ = now;
        return;
    }
    UpdJob j;
    j.kind = UpdJob::Begin;
    j.from = UpdFrom::Net;
    j.id = ask_ = ++ids_;
    j.size = (uint32_t)row_.size;
    j.sig = sig_;
    if (low_)
        j.min_seq = row_.seq;
    to(Step::Begin, UpdPhase::Downloading, UpdWhy::None, now);
    art_->update(std::move(j));
}

void UpdFetch::step_ask(const UpdFacts& f, int64_t now)
{
    HandFacts hand = f.hand;
    hand.still = true;
    switch (net_.ready(now, hand)) {
    case HandNet::Go::Ready:
        break;
    case HandNet::Go::NoLink:
    case HandNet::Go::Late:
        pause(UpdWhy::NoNetwork, now);
        return;
    default:
        return;
    }
    HttpRequest r;
    r.url = upd_url(row_.version);
    r.cls = NetClass::Download;
    r.hosts = {kUpdHost};
    r.same_host = true;
    r.body_cap = row_.size - off_;
    r.range_from = off_ ? (int64_t)off_ : -1;
    r.max_idle_ms = kFetchConnIdleMs;
    drop_sink();
    sink_ = std::make_shared<UpdSink>(art_, service_, ask_, off_, (uint32_t)row_.size);
    switch (net_.load(now, std::move(r), sink_, kUpdLoadRoom)) {
    case HandNet::Go::Ready:
        to(Step::Load, UpdPhase::Downloading, UpdWhy::None, now);
        return;
    case HandNet::Go::NoRoom:
        pause(UpdWhy::Memory, now);
        return;
    default:
        drop_sink();
        return;
    }
}

void UpdFetch::step_load(int64_t now)
{
    if (!net_.asked()) {
        drop_sink();
        to(Step::Ask, UpdPhase::Downloading, UpdWhy::None, now);
        return;
    }
    if (sink_->bad()) {
        end(UpdPhase::Failed, UpdWhy::Mismatch, now);
        return;
    }
    uint32_t n = sink_->got();
    if (n != seen_) {
        seen_ = n;
        moved_at_ = now;
        view_.done = off_ + n;
    }
}

void UpdFetch::step(const UpdFacts& f, int64_t now)
{
    if (view_.phase == UpdPhase::Waiting && now - from_ >= kUpdKeepMs)
        net_.keep(false);
    switch (step_) {
    case Step::List:
    case Step::Sig:
        step_text(f, now);
        return;
    case Step::Begin:
        step_begin(now);
        return;
    case Step::Ask:
        step_ask(f, now);
        return;
    case Step::Load:
        step_load(now);
        return;
    case Step::Pause:
        if (now >= next_at_) {
            to(Step::Begin, UpdPhase::Downloading, UpdWhy::None, now);
            step_begin(now);
        }
        return;
    case Step::None:
    case Step::Verify:
    case Step::End:
        return;
    }
}

void UpdFetch::tick(int64_t now, const UpdFacts& f)
{
    lit_ = f.hand.screen_on;
    UpdDone d;
    while (art_->take_update(d, UpdFrom::Net))
        stored(d, f, now);
    NetDone nd;
    std::shared_ptr<NetSink> sink;
    while (net_.take(now, nd, sink))
        got(nd, *sink, now);
    net_.seen(now, f.hand);
    guard(f, now);
    kick_ = false;
    step(f, now);
    uint64_t at = view_.phase == UpdPhase::Checking ? art_->update_read() : view_.done;
    view_.percent = view_.phase == UpdPhase::Done ? 100
                    : view_.size                  ? (int)std::min<uint64_t>(at * 100 / view_.size, 99)
                                                  : 0;
    view_.waited_s = busy() && !day_ ? (int)((now - from_) / 1000) : 0;
    view_.still_s = step_ == Step::Ask || step_ == Step::Load ? (int)((now - moved_at_) / 1000) : 0;
    view_.retry_s = step_ == Step::Pause ? (int)(std::max<int64_t>(next_at_ - now, 0) + 999) / 1000 : 0;
}

int64_t UpdFetch::due(int64_t now) const
{
    if (!busy())
        return -1;
    if (step_ == Step::Pause)
        return lit_ ? std::min(next_at_, now + kUpdLitMs) : next_at_;
    return now + (lit_ ? kUpdLitMs : kUpdDarkMs);
}

}
