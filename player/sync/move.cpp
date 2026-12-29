#include "move.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

#include "bytes.h"

namespace fd {

namespace {

namespace m = proto::msg;
namespace tq = proto::tag::SYNC_GET;
namespace tr = proto::tag::SYNC_GET_reply;

constexpr uint64_t kMark = (uint64_t)proto::fileMarkBytes, kChunk = (uint64_t)proto::fileChunk;
constexpr uint64_t kTag = 3;
static_assert(kChunk + kTag + 2 * (8 + kTag) + 1 + kTag + 32 + kTag <= (uint64_t)proto::maxPayload);

uint64_t chunk_of(uint64_t at, uint64_t size)
{
    return std::min({kChunk, size - at, kMark - at % kMark});
}

bool body_of(const LinkFrame& f, bool reply, LinkBody& b)
{
    bool is = f.flags & proto::flagReply;
    return f.type == m::SYNC_GET && is == reply && !(f.flags & proto::flagError) &&
           link_decode_frame(f, b) == LinkFault::None;
}

}

std::vector<uint8_t> sync_get_frame(const SyncAskOf& a, uint16_t seq)
{
    LinkWriter w;
    w.u8(tq::what, (uint8_t)a.what).u8(tq::kind, (uint8_t)a.kind).u64(tq::key, a.key).u64(tq::stamp, a.stamp);
    if (a.offset)
        w.u64(tq::offset, a.offset);
    return link_frame(m::SYNC_GET, 0, seq, w.data());
}

bool sync_get_parse(const LinkFrame& f, SyncAskOf& out)
{
    LinkBody b;
    if (!body_of(f, false, b))
        return false;
    uint64_t what = b.u("what", 255), kind = b.u("kind", 255);
    if (what > (uint8_t)SyncWants::Data || kind >= kLogKinds)
        return false;
    out.what = (SyncWants)what;
    out.kind = (LogKind)kind;
    out.key = b.u("key");
    out.stamp = b.u("stamp");
    out.offset = b.u("offset");
    return true;
}

std::vector<uint8_t> sync_gave_frame(const SyncGave& g, uint16_t seq)
{
    LinkWriter w;
    if (g.no != SyncWhy::None)
        w.u8(tr::no, (uint8_t)g.no);
    if (g.has_entry) {
        std::vector<uint8_t> e = log_bytes(g.entry);
        w.bytes(tr::entry, e.data(), e.size());
    }
    if (!g.data.empty() || g.end) {
        w.u64(tr::offset, g.offset).u64(tr::size, g.size).bytes(tr::data, g.data.data(), g.data.size());
        w.flag(tr::end, g.end);
    }
    if (!g.sha.empty())
        w.bytes(tr::sha, g.sha.data(), g.sha.size());
    return link_frame(m::SYNC_GET, proto::flagReply, seq, w.data());
}

bool sync_gave_parse(const LinkFrame& f, SyncGave& out)
{
    LinkBody b;
    if (!body_of(f, true, b))
        return false;
    SyncGave g;
    uint64_t no = b.u("no");
    if (no > (uint8_t)SyncWhy::Broken)
        return false;
    g.no = (SyncWhy)no;
    if (b.has("entry")) {
        std::string raw = b.str("entry");
        g.has_entry = true;
        if (raw.size() > kLogEntryMax + 4 ||
            !log_parse(std::vector<uint8_t>(raw.begin(), raw.end()), g.entry) || (uint8_t)g.entry.kind >= kLogKinds)
            return false;
    }
    g.size = b.u("size");
    g.offset = b.u("offset");
    g.data = b.str("data");
    g.sha = b.str("sha");
    g.end = b.u("end");
    if (g.data.size() > kChunk || g.offset > g.size || g.data.size() > g.size - g.offset ||
        (!g.sha.empty() && g.sha.size() != 32))
        return false;
    out = std::move(g);
    return true;
}

bool SyncGive::ask(const LinkFrame& f)
{
    Wait w;
    w.seq = f.seq;
    if (asks_.size() >= kSyncAsksMax || !sync_get_parse(f, w.ask))
        return false;
    asks_.push_back(w);
    return true;
}

void SyncGive::send(const SyncGave& g, uint16_t seq) { cut_ = !o_.send(sync_gave_frame(g, seq)) || cut_; }

void SyncGive::no(const Wait& w, SyncWhy why)
{
    SyncGave g;
    g.no = why;
    send(g, w.seq);
}

void SyncGive::shut()
{
    uint32_t was = std::exchange(id_, 0);
    fd_ = -1;
    opening_ = broken_ = false;
    if (was)
        o_.desk->pass(SyncHand::Shut, was);
}

void SyncGive::told(const SyncBack& b, int64_t now)
{
    if (b.id != id_ || !id_)
        return;
    if (b.what == SyncTell::Shut) {
        shut();
        return;
    }
    if (!opening_)
        return;
    opening_ = false;
    used_ = now;
    if (b.held) {
        id_ = 0;
        until_ = now + kSyncHeldMs;
        return;
    }
    broken_ = b.what != SyncTell::File || b.size != size_ || b.mtime >> 1 != mtime_ >> 1;
    if (b.what == SyncTell::File)
        fd_ = b.fd;
}

bool SyncGive::seek(uint64_t offset)
{
    const Spot* best = nullptr;
    for (const Spot& s : spots_)
        if (s.at && s.at <= offset && (!best || s.at > best->at))
            best = &s;
    if (offset >= hashed_ && (!best || best->at <= hashed_))
        return true;
    if (best) {
        hash_ = best->hash;
        hashed_ = best->at;
        return true;
    }
    if (offset && ++backs_ > kSyncBackMax)
        return false;
    hash_.reset();
    hashed_ = 0;
    for (Spot& s : spots_)
        s.at = 0;
    return true;
}

bool SyncGive::data(const Wait& w, int64_t now)
{
    if (!id_ || key_ != w.ask.key || stamp_ != w.ask.stamp) {
        shut();
        SyncFound f;
        if (!o_.find(w.ask, f)) {
            no(w, SyncWhy::Gone);
            return true;
        }
        id_ = o_.id();
        if (key_ != w.ask.key || stamp_ != w.ask.stamp) {
            backs_ = 0;
            for (Spot& s : spots_)
                s.at = 0;
        }
        key_ = w.ask.key;
        stamp_ = w.ask.stamp;
        size_ = f.entry.item.size;
        mtime_ = f.entry.item.mtime;
        hash_.reset();
        hashed_ = 0;
        opening_ = true;
        used_ = now;
        SyncPass p;
        p.what = SyncHand::Look;
        p.id = id_;
        p.area = f.area;
        p.entry = std::move(f.entry);
        o_.desk->pass(std::move(p));
        return false;
    }
    if (opening_)
        return false;
    used_ = now;
    if (broken_ || w.ask.offset > size_) {
        no(w, broken_ ? SyncWhy::Newer : SyncWhy::Refused);
        return true;
    }
    if (!seek(w.ask.offset)) {
        no(w, SyncWhy::Refused);
        return true;
    }
    std::string buf;
    auto read = [&](uint64_t n) {
        buf.resize(n);
        size_t have = 0;
        while (have < n) {
            ssize_t r = pread(fd_, buf.data() + have, n - have, (off_t)(hashed_ + have));
            if (r < 0 && errno == EINTR)
                continue;
            if (r <= 0)
                return false;
            have += (size_t)r;
        }
        hash_.add(buf.data(), n);
        hashed_ += n;
        if (n && hashed_ % kMark == 0 && hashed_ > spots_[0].at) {
            spots_[1] = spots_[0];
            spots_[0].at = hashed_;
            spots_[0].hash = hash_;
        }
        return true;
    };
    for (uint64_t went = 0; hashed_ < w.ask.offset; went += buf.size()) {
        if (went >= kSyncHashStep)
            return false;
        if (!read(std::min({(uint64_t)65536, w.ask.offset - hashed_, kMark - hashed_ % kMark}))) {
            broken_ = true;
            no(w, SyncWhy::Broken);
            return true;
        }
    }
    SyncGave g;
    g.offset = w.ask.offset;
    g.size = size_;
    if (!read(chunk_of(hashed_, size_))) {
        fprintf(stderr, "funeos: sync read at %llu: %s\n", (unsigned long long)hashed_, strerror(errno));
        broken_ = true;
        no(w, SyncWhy::Broken);
        return true;
    }
    g.data = std::move(buf);
    g.end = hashed_ == size_;
    if (g.end) {
        struct stat st {};
        if (fstat(fd_, &st) != 0 || (uint64_t)st.st_size != size_ || st.st_mtime >> 1 != mtime_ >> 1) {
            broken_ = true;
            no(w, SyncWhy::Newer);
            return true;
        }
    }
    if (g.end || hashed_ % kMark == 0) {
        uint8_t h[32];
        if (!hash_.end(h)) {
            broken_ = true;
            no(w, SyncWhy::Broken);
            return true;
        }
        g.sha.assign((const char*)h, sizeof h);
    }
    send(g, w.seq);
    return true;
}

bool SyncGive::step(int64_t now, bool read)
{
    for (int i = 0; i < 4 && !asks_.empty(); i++) {
        Wait w = asks_.front();
        if (w.ask.what == SyncWants::Entry) {
            SyncFound f;
            asks_.pop_front();
            if (!o_.find(w.ask, f)) {
                no(w, SyncWhy::Gone);
                continue;
            }
            SyncGave g;
            g.has_entry = true;
            g.entry = std::move(f.entry);
            send(g, w.seq);
            continue;
        }
        if (w.ask.kind != LogKind::File) {
            asks_.pop_front();
            no(w, SyncWhy::Refused);
            continue;
        }
        if (!read || now < until_)
            break;
        if (!data(w, now))
            return !opening_;
        asks_.pop_front();
    }
    if (id_ && !opening_ && (asks_.empty() || !read) && now - used_ >= kSyncFileIdleMs)
        shut();
    return read && now >= until_ && !asks_.empty();
}

SyncGet::SyncGet(SyncGetOptions o, std::vector<SyncWork> work) : o_(std::move(o)), work_(std::move(work))
{
    songs_ = (size_t)std::count_if(work_.begin(), work_.end(), [](const SyncWork& w) { return w.step == SyncStep::Add; });
}

bool SyncGet::ask(const SyncAskOf& a, uint16_t seq)
{
    cut_ = !o_.send(sync_get_frame(a, seq)) || cut_;
    return !cut_;
}

void SyncGet::miss(const std::string& name, uint8_t code, const std::string& text)
{
    failed_++;
    if (nots_.size() < kSyncNotMax)
        nots_.push_back({name, code, text});
}

void SyncGet::take(const SyncWork& w, SyncGave g)
{
    if (g.no != SyncWhy::None || !g.has_entry) {
        miss("", 0, g.no == SyncWhy::Gone ? "gone" : "refused");
        return;
    }
    if (g.entry.kind != w.kind || g.entry.key != w.key || g.entry.hlc != w.stamp || g.entry.origin != w.origin ||
        !o_.good(w, g.entry)) {
        miss(g.entry.item.name, 0, "refused");
        return;
    }
    if (w.step == SyncStep::Stamp) {
        if (o_.stamp(w, std::move(g.entry)))
            taken_++;
        else
            miss("", 0, "not stored");
        return;
    }
    ready_.push_back({w, std::move(g.entry), 0});
}

bool SyncGet::gave(const LinkFrame& f)
{
    SyncGave g;
    if (!sync_gave_parse(f, g))
        return false;
    if (auto it = heads_.find(f.seq); it != heads_.end()) {
        SyncWork w = work_[it->second];
        heads_.erase(it);
        moved_ = true;
        take(w, std::move(g));
        return true;
    }
    auto it = chunks_.find(f.seq);
    if (it == chunks_.end())
        return true;
    uint64_t at = it->second;
    chunks_.erase(it);
    if (st_ != St::Pulling)
        return true;
    if (at != got_)
        return false;
    moved_ = true;
    if (g.no == SyncWhy::None && (g.offset != at || g.size != cur_.entry.item.size ||
                                  g.data.size() != chunk_of(at, g.size) || g.end != (at + g.data.size() == g.size)))
        return false;
    chunk(std::move(g));
    return true;
}

void SyncGet::drop(bool discard)
{
    SyncPass p;
    p.what = SyncHand::Drop;
    p.id = id_;
    p.discard = discard;
    o_.desk->pass(std::move(p));
}

void SyncGet::again()
{
    finish();
    ready_.push_front(std::move(cur_));
}

int64_t SyncGet::slack() const
{
    uint64_t size = cur_.entry.item.size;
    bool here = st_ == St::Offered || st_ == St::Marked || st_ == St::Sealed;
    return (int64_t)((here ? size : st_ == St::Pulling && got_ == from_ ? got_ : 0) / kSyncSlowBytesMs);
}

void SyncGet::finish()
{
    chunks_.clear();
    st_ = St::None;
    id_ = 0;
    sha_.clear();
}

void SyncGet::chunk(SyncGave g)
{
    uint64_t end = g.offset + g.data.size();
    bool mark = !g.data.empty() && end % kMark == 0;
    if (g.no != SyncWhy::None || ((mark || g.end) && g.sha.empty())) {
        drop(false);
        miss(cur_.entry.item.name, 0, g.no == SyncWhy::Newer ? "changed" : "not read");
        finish();
        return;
    }
    if (!g.data.empty()) {
        SyncPass p;
        p.what = SyncHand::Data;
        p.id = id_;
        p.offset = g.offset;
        p.data = std::move(g.data);
        o_.desk->pass(std::move(p));
    }
    got_ = end;
    if (g.end)
        sha_ = g.sha;
    if (!mark && !g.end)
        return;
    SyncPass p;
    p.what = mark ? SyncHand::Mark : SyncHand::End;
    p.id = id_;
    p.offset = end;
    p.data = std::move(g.sha);
    o_.desk->pass(std::move(p));
    st_ = mark ? St::Marked : St::Sealed;
}

void SyncGet::told(const SyncBack& b)
{
    if (b.id != id_ || st_ == St::None)
        return;
    moved_ = moved_ || !b.held;
    switch (b.what) {
    case SyncTell::Ready:
        asked_ = got_ = wrote_ = from_ = b.offset;
        st_ = St::Pulling;
        break;
    case SyncTell::Wrote:
        wrote_ = std::max(wrote_, b.offset);
        break;
    case SyncTell::Good:
        if (st_ != St::Marked)
            break;
        if (b.offset == got_ && got_ == cur_.entry.item.size) {
            SyncPass p;
            p.what = SyncHand::End;
            p.id = id_;
            p.offset = got_;
            p.data = std::move(sha_);
            o_.desk->pass(std::move(p));
            st_ = St::Sealed;
            break;
        }
        if (b.offset != got_ && cur_.missed == got_) {
            drop(true);
            if (cur_.fresh) {
                miss(cur_.entry.item.name, proto::err::crc, "not read");
                finish();
            } else {
                cur_.fresh = true;
                cur_.missed = UINT64_MAX;
                again();
            }
            break;
        }
        cur_.missed = b.offset != got_ ? got_ : cur_.missed;
        chunks_.clear();
        asked_ = got_ = wrote_ = from_ = b.offset;
        st_ = St::Pulling;
        break;
    case SyncTell::Landed:
        taken_++;
        landed_++;
        finish();
        break;
    case SyncTell::Not:
        if (b.held) {
            held_ = true;
            again();
            break;
        }
        if (b.code == proto::err::crc ? !std::exchange(cur_.fresh, true) : b.again && ++cur_.tries < kSyncTriesMax) {
            again();
            break;
        }
        if (b.code == proto::err::noSpace)
            full_[cur_.work.at == SyncAt::Area] = true;
        miss(cur_.entry.item.name, b.code, b.text);
        finish();
        break;
    default:
        break;
    }
}

void SyncGet::pull()
{
    uint64_t size = cur_.entry.item.size;
    if (got_ == size) {
        if (!chunks_.empty() || !o_.room())
            return;
        uint16_t s = o_.seq();
        chunks_[s] = size;
        (void)ask({SyncWants::Data, LogKind::File, cur_.work.key, cur_.work.stamp, size}, s);
        return;
    }
    uint64_t stop = std::min(size, (got_ / kMark + 1) * kMark);
    while (asked_ < stop && asked_ - wrote_ < kSyncAhead && chunks_.size() < kSyncAsksMax / 2 && o_.room()) {
        uint16_t s = o_.seq();
        chunks_[s] = asked_;
        if (!ask({SyncWants::Data, LogKind::File, cur_.work.key, cur_.work.stamp, asked_}, s))
            return;
        asked_ += chunk_of(asked_, size);
    }
}

void SyncGet::step(bool go, int64_t now)
{
    if (std::exchange(held_, false))
        until_ = now + kSyncHeldMs;
    paused_ = paused_ || !go;
    if (done_ || !go || now < until_)
        return;
    if (std::exchange(paused_, false))
        from_ = got_;
    while (next_ < work_.size() && heads_.size() + ready_.size() < kSyncEntriesAhead && o_.room()) {
        const SyncWork& w = work_[next_];
        if (full_[w.at == SyncAt::Area] && w.step == SyncStep::Add) {
            next_++;
            miss("", proto::err::noSpace, "card full");
            continue;
        }
        uint16_t s = o_.seq();
        heads_[s] = next_++;
        if (!ask({SyncWants::Entry, w.kind, w.key, w.stamp, 0}, s))
            return;
    }
    if (st_ == St::None && !ready_.empty()) {
        cur_ = std::move(ready_.front());
        ready_.pop_front();
        id_ = o_.id();
        st_ = St::Offered;
        SyncPass p;
        p.what = SyncHand::Offer;
        p.id = id_;
        p.area = cur_.work.at == SyncAt::Area;
        p.storage = o_.storage(cur_.work.at);
        p.entry = cur_.entry;
        o_.desk->pass(std::move(p));
    }
    if (st_ == St::Pulling)
        pull();
    if (next_ == work_.size() && heads_.empty() && ready_.empty() && st_ == St::None) {
        done_ = true;
        o_.desk->pass(SyncHand::Rest, 0);
    }
}

void SyncGet::stop()
{
    if (done_)
        return;
    done_ = true;
    if (st_ != St::None && st_ != St::Sealed)
        drop(false);
    o_.desk->pass(SyncHand::Rest, 0);
    finish();
}

}
