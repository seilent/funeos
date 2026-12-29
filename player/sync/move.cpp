#include "move.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

#include "../lib/playlists.h"
#include "../lib/util.h"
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

bool together(const SyncWork& a, const SyncWork& b)
{
    if (a.step == SyncStep::Rename || b.step == SyncStep::Rename)
        return a.step == b.step && a.at == b.at;
    return a.at == b.at && (sync_list_kind(a.kind) ? sync_list_kind(b.kind) && a.from == b.from : a.kind == b.kind);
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
    if (kind_ != LogKind::File)
        mtime_ = b.mtime;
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
    if (!id_ || kind_ != w.ask.kind || key_ != w.ask.key || stamp_ != w.ask.stamp) {
        shut();
        SyncFound f;
        if (!o_.find(w.ask, f)) {
            no(w, SyncWhy::Gone);
            return true;
        }
        id_ = o_.id();
        if (kind_ != w.ask.kind || key_ != w.ask.key || stamp_ != w.ask.stamp) {
            backs_ = 0;
            for (Spot& s : spots_)
                s.at = 0;
        }
        kind_ = w.ask.kind;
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
            if (sync_text_kind(g.entry.kind)) {
                if (g.entry.item.size > kSyncOwnMax) {
                    g.no = SyncWhy::Refused;
                } else if (!o_.text(g.entry, g.data)) {
                    no(w, SyncWhy::Newer);
                    continue;
                } else {
                    g.size = g.data.size();
                    g.end = true;
                }
            }
            send(g, w.seq);
            continue;
        }
        if (w.ask.kind != LogKind::File && (!sync_store_kind(w.ask.kind) || w.ask.kind == LogKind::ArtBlock)) {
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
    songs_ = (size_t)std::count_if(work_.begin(), work_.end(), [](const SyncWork& w) {
        return (w.step == SyncStep::Add || w.step == SyncStep::Replace) && w.kind == LogKind::File;
    });
    for (const SyncWork& w : work_)
        if (w.step == SyncStep::Remove && w.kind == LogKind::File && w.with == SyncWith::None)
            folders_[folder(w)].songs++;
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

SyncGet::Head& SyncGet::group(const SyncWork& w)
{
    for (Head& h : ready_)
        if (h.many() && together(h.work, w) && (h.list || h.fits()))
            return h;
    ready_.emplace_back();
    Head& h = ready_.back();
    h.work = w;
    if (sync_list_kind(w.kind)) {
        h.list = std::make_shared<ListIn>();
        h.list->area = w.at == SyncAt::Area;
    } else {
        h.marks = std::make_shared<MarksIn>();
        h.marks->kind = w.kind;
    }
    return h;
}

void SyncGet::put(const SyncWork& w, LogEntry e)
{
    bool here = true, area = o_.area(w, e, here), gone = e.item.flags & kLogGone;
    if (!sync_list_kind(w.kind)) {
        Head& h = group(w);
        MarksIn& m = *h.marks;
        h.works.push_back(w);
        h.weight += log_bytes(e).size();
        m.losses = m.losses || gone || o_.under;
        m.marks.push_back({std::move(e), w.own, area, here});
        return;
    }
    Head& h = group(w);
    ListIn& l = *h.list;
    if (h.big)
        return;
    h.works.push_back(w);
    l.list = e.item.name;
    if (w.kind == LogKind::Playlist) {
        l.made = true;
        l.own = w.own;
        l.entry = std::move(e);
        return;
    }
    ListRowIn r;
    if (!row_split(e.item.value, r.row, r.n, r.before)) {
        miss(e.item.name, 0, "refused");
        return;
    }
    h.weight += gone ? 0 : r.row.size() + 1;
    if (h.weight > kListReadMax) {
        h.big = true;
        lists_.push_back(h.work);
        std::vector<SyncWork>().swap(h.works);
        std::vector<ListRowIn>().swap(l.rows);
        return;
    }
    r.key = e.key;
    r.stamp = e.hlc;
    r.act = gone && !e.hlc ? 0 : row_act(e);
    r.origin = e.origin;
    r.by = e.prov.by;
    r.at = e.prov.at;
    r.by_kind = e.prov.by_kind;
    r.flags = e.item.flags;
    r.clock = e.clock;
    r.own = w.own;
    r.area = area;
    l.losses = l.losses || gone;
    l.primary = o_.under != 0;
    l.rows.push_back(std::move(r));
}

void SyncGet::put_name(const SyncWork& w, LogEntry e)
{
    SwapItem i;
    if (!o_.old(w, i)) {
        miss(e.item.name, 0, "changed");
        return;
    }
    if (!log_same_type(i.pair.from, e.item.name)) {
        unfit_.push_back(w);
        miss(e.item.name, proto::err::badValue, "refused");
        return;
    }
    i.pair.to = e.item.name;
    i.pair.theirs = true;
    i.pair.entry = std::move(e);
    const size_t bytes = 128 + i.pair.from.size() + 2 * i.pair.to.size() + log_bytes(i.pair.entry).size();
    auto h = std::find_if(ready_.begin(), ready_.end(), [&](const Head& x) {
        return !x.names.empty() && together(x.work, w) && x.names.size() < kSwapPairs && x.room >= bytes;
    });
    if (h == ready_.end()) {
        ready_.emplace_back();
        h = ready_.end() - 1;
        h->work = w;
    }
    h->works.push_back(w);
    h->names.push_back(std::move(i));
    h->room -= std::min(h->room, bytes);
}

void SyncGet::left_out(const SyncWork& w, const std::string& name, const std::string& text)
{
    if (!sync_list_kind(w.kind) || w.step == SyncStep::Stamp) {
        miss(name, 0, text);
        return;
    }
    Head& h = group(w);
    h.cut = true;
    if (!name.empty())
        h.list->list = name;
}

bool SyncGet::whole(const Head& h) const
{
    if (!h.many() || h.names.size() >= kSwapPairs || (!h.names.empty() && h.room < kSyncNameMost) ||
        (h.marks && !h.fits()))
        return true;
    return (next_ == work_.size() || !together(work_[next_], h.work)) &&
           std::none_of(heads_.begin(), heads_.end(), [&](const auto& x) { return together(work_[x.second], h.work); });
}

void SyncGet::take(const SyncWork& w, SyncGave g)
{
    if (g.no == SyncWhy::Refused && g.has_entry && sync_text_kind(w.kind) && g.entry.kind == w.kind &&
        g.entry.key == w.key && g.entry.item.size > kSyncOwnMax && o_.good(w, g.entry)) {
        unfit_.push_back(w);
        miss(g.entry.item.name, proto::err::tooBig, "too long");
        return;
    }
    if (g.no != SyncWhy::None || !g.has_entry) {
        left_out(w, "", g.no == SyncWhy::Gone ? "gone" : g.no == SyncWhy::Newer ? "changed" : "refused");
        return;
    }
    if (g.entry.kind != w.kind || g.entry.key != w.key || g.entry.hlc != w.stamp || g.entry.origin != w.origin ||
        !o_.good(w, g.entry)) {
        left_out(w, g.entry.item.name, "refused");
        return;
    }
    if (w.step == SyncStep::Stamp && !(w.own && w.kind == LogKind::File)) {
        if (o_.stamp(w, std::move(g.entry)))
            taken_++;
        else
            miss("", 0, "not stored");
        return;
    }
    if (w.step == SyncStep::Rename)
        return put_name(w, std::move(g.entry));
    if (sync_mark_kind(w.kind))
        return put(w, std::move(g.entry));
    const LogItem& i = g.entry.item;
    if (stuck_ && sync_store_kind(w.kind) && !probe_) {
        park(asked_no_);
        return;
    }
    if (sync_text_kind(w.kind) && (!g.end || g.offset || g.data.size() != i.size ||
                                   crc32((const uint8_t*)g.data.data(), g.data.size()) != i.crc)) {
        miss(i.name, 0, "not read");
        return;
    }
    if (sync_store_kind(w.kind)) {
        Head h;
        h.work = w;
        h.works = {w};
        h.no = asked_no_;
        h.art = std::make_shared<ArtIn>();
        bool here = true;
        h.art->area = o_.area(w, g.entry, here);
        if (!here || (w.kind != LogKind::ArtBlock && (!i.size || i.size > sync_store_max(w.kind)))) {
            unfit_.push_back(w);
            miss(i.name, here ? proto::err::tooBig : 0, here ? "too long" : "song not here");
            return;
        }
        h.entry = std::move(g.entry);
        ready_.push_back(std::move(h));
        return;
    }
    ready_.push_back({w, std::move(g.entry), sync_text_kind(w.kind) ? std::move(g.data) : std::string(), 0});
}

bool SyncGet::gave(const LinkFrame& f)
{
    SyncGave g;
    if (!sync_gave_parse(f, g))
        return false;
    if (auto it = heads_.find(f.seq); it != heads_.end()) {
        SyncWork w = work_[it->second];
        size_t had = ready_.size();
        asked_no_ = it->second;
        heads_.erase(it);
        moved_ = true;
        take(w, std::move(g));
        probe_ = probe_ && ready_.size() > had;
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
    Head h = std::move(cur_);
    finish();
    ready_.push_front(std::move(h));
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
    cur_.bytes.reset();
    cur_.art.reset();
}

void SyncGet::store_chunk(SyncGave g)
{
    std::string& b = *cur_.bytes;
    b += g.data;
    hash_.add(g.data.data(), g.data.size());
    got_ = wrote_ = b.size();
    if (!g.end)
        return;
    uint8_t h[32];
    const LogItem& i = cur_.entry.item;
    if (!hash_.end(h) || g.sha != std::string((const char*)h, sizeof h) ||
        (i.crc && crc32((const uint8_t*)b.data(), b.size()) != i.crc)) {
        miss(i.name, proto::err::crc, "not read");
        finish();
        return;
    }
    hand();
}

void SyncGet::chunk(SyncGave g)
{
    if (cur_.art && g.no == SyncWhy::None && (!g.end || !g.sha.empty())) {
        store_chunk(std::move(g));
        return;
    }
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
        if (cur_.art) {
            stuck_ = probe_ = false;
            cur_.bytes = std::make_shared<std::string>();
            cur_.bytes->reserve(cur_.entry.item.size);
            hash_.reset();
        }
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
    case SyncTell::Missed:
        miss(b.name.empty() ? cur_.entry.item.name : b.name, b.code, b.text);
        break;
    case SyncTell::Named: {
        if (!cur_.gone.empty())
            return went_away(b);
        Head busy;
        taken_ += (size_t)b.size;
        alone_ = b.size ? 0 : alone_;
        for (size_t k = 0; k < cur_.names.size(); k++) {
            const uint64_t from = hash64(cur_.names[k].pair.from);
            if (std::find(b.busy.begin(), b.busy.end(), from) != b.busy.end()) {
                busy.names.push_back(cur_.names[k]);
                busy.works.push_back(cur_.works[k]);
            } else if (std::find(b.unfit.begin(), b.unfit.end(), from) != b.unfit.end()) {
                unfit_.push_back(cur_.works[k]);
                miss(cur_.names[k].pair.to, proto::err::exists, "name taken");
            }
        }
        busy.work = cur_.work;
        finish();
        if (!busy.names.empty()) {
            behind_ = true;
            in_use_.push_back(std::move(busy));
        }
        break;
    }
    case SyncTell::Landed:
        for (const SyncWork& w : cur_.works)
            if (std::find(b.unfit.begin(), b.unfit.end(), w.key) != b.unfit.end())
                unfit_.push_back(w);
        taken_ += cur_.work.kind == LogKind::File ? 1 : (size_t)b.size;
        landed_ += cur_.work.kind == LogKind::File;
        alone_ = 0;
        if (cur_.art)
            stuck_ = probe_ = false;
        finish();
        break;
    case SyncTell::Not:
        if (b.held) {
            held_ = true;
            again();
            break;
        }
        if (b.in_use && cur_.art) {
            waits_ = stuck_ = true;
            probe_ = false;
            park(cur_.no);
            for (const Head& h : ready_)
                if (h.art)
                    park(h.no);
            ready_.erase(std::remove_if(ready_.begin(), ready_.end(), [](const Head& h) { return h.art != nullptr; }),
                         ready_.end());
            finish();
            break;
        }
        if (b.in_use) {
            behind_ = true;
            Head h = std::move(cur_);
            finish();
            in_use_.push_back(std::move(h));
            break;
        }
        if (b.code == proto::err::crc ? !std::exchange(cur_.fresh, true) : b.again && ++cur_.tries < kSyncTriesMax) {
            again();
            break;
        }
        if (!cur_.gone.empty())
            return fail_gone(b.code, b.text);
        if (b.code == proto::err::noSpace && cur_.work.kind == LogKind::File)
            full_[cur_.work.at == SyncAt::Area] = true;
        if (b.code == proto::err::refused && cur_.list)
            lists_.push_back(cur_.work);
        else if (b.code == proto::err::refused && cur_.many())
            unfit_.insert(unfit_.end(), cur_.works.begin(), cur_.works.end());
        else if (b.code == proto::err::refused && sync_own_kind(cur_.work.kind))
            unfit_.push_back(cur_.work);
        miss(cur_.list           ? cur_.list->list
             : cur_.names.empty() ? cur_.entry.item.name
                                  : cur_.names[0].pair.to,
             b.code, b.text);
        probe_ = false;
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
        (void)ask({SyncWants::Data, cur_.work.kind, cur_.work.key, cur_.work.stamp, size}, s);
        return;
    }
    uint64_t stop = std::min(size, (got_ / kMark + 1) * kMark);
    while (asked_ < stop && asked_ - wrote_ < kSyncAhead && chunks_.size() < kSyncAsksMax / 2 && o_.room()) {
        uint16_t s = o_.seq();
        chunks_[s] = asked_;
        if (!ask({SyncWants::Data, cur_.work.kind, cur_.work.key, cur_.work.stamp, asked_}, s))
            return;
        asked_ += chunk_of(asked_, size);
    }
}

void SyncGet::step(bool go, int64_t now)
{
    if (std::exchange(held_, false)) {
        until_ = now + kSyncHeldMs;
        alone_ = 0;
    }
    if (std::exchange(behind_, false))
        in_use_.back().at = now + kSyncHeldMs;
    paused_ = paused_ || !go;
    if (done_ || !go || now < until_)
        return;
    if (std::exchange(paused_, false)) {
        from_ = got_;
        alone_ = 0;
    }
    if (std::exchange(waits_, false))
        stuck_at_ = now + kSyncHeldMs;
    bool parked = rest() && (probe_ || (heads_.empty() && ready_.empty() && (st_ == St::None || cur_.at)));
    alone_ = !parked ? 0 : alone_ ? alone_ : now;
    if (last() && st_ == St::None && now - alone_ >= kSyncInUseMs)
        give_up();
    for (size_t i = 0; o_.room() && pick(i, now);) {
        const SyncWork& w = work_[i];
        if (!ahead(w))
            break;
        if (w.step == SyncStep::Remove && (w.kind == LogKind::File || w.kind == LogKind::Playlist)) {
            drop_files();
            continue;
        }
        if (w.step == SyncStep::Remove) {
            LogEntry e;
            went(i);
            if (!o_.lost(w, e))
                left_out(w, "", "changed");
            else if (sync_store_kind(w.kind))
                drop_store(w, std::move(e), i);
            else if (sync_own_kind(w.kind))
                drop_own(w, std::move(e));
            else
                put(w, std::move(e));
            continue;
        }
        if (full_[w.at == SyncAt::Area] && w.step == SyncStep::Add && w.kind == LogKind::File) {
            went(i);
            miss("", proto::err::noSpace, "card full");
            continue;
        }
        uint16_t s = o_.seq();
        heads_[s] = i;
        went(i);
        if (!ask({SyncWants::Entry, w.kind, w.key, w.stamp, 0}, s))
            return;
    }
    while (st_ == St::None && !ready_.empty() && whole(ready_.front())) {
        Head h = std::move(ready_.front());
        ready_.pop_front();
        start(std::move(h), now);
    }
    while (last() && st_ == St::None && !in_use_.empty() && now >= in_use_.front().at) {
        Head h = std::move(in_use_.front());
        in_use_.pop_front();
        start(std::move(h), now);
    }
    if (st_ == St::Pulling)
        pull();
    if (last() && in_use_.empty() && !stores_left() && st_ == St::None) {
        done_ = true;
        o_.desk->pass(SyncHand::Rest, 0);
    }
}

size_t SyncGet::store() const
{
    if (store_next_ < store_end_)
        return store_next_;
    auto it = back_.upper_bound(asked_no_);
    return it == back_.end() ? *back_.begin() : *it;
}

void SyncGet::drop_store(const SyncWork& w, LogEntry e, size_t i)
{
    Head h;
    bool here = true;
    h.work = w;
    h.works = {w};
    h.no = i;
    h.art = std::make_shared<ArtIn>();
    h.art->area = o_.area(w, e, here);
    h.entry = std::move(e);
    ready_.push_back(std::move(h));
}

void SyncGet::drop_own(const SyncWork& w, LogEntry e)
{
    Head h;
    h.work = w;
    h.works = {w};
    h.entry = std::move(e);
    ready_.push_back(std::move(h));
}

void SyncGet::drop_files()
{
    Head h;
    std::vector<bool> out;
    h.work = work_[next_];
    auto same = [&](size_t i) {
        return i < work_.size() && work_[i].step == SyncStep::Remove && work_[i].kind == h.work.kind &&
               work_[i].at == h.work.at;
    };
    while (same(next_)) {
        size_t n = 1;
        while (n < kSyncGoneMost && work_[next_ + n - 1].tie && same(next_ + n))
            n++;
        if (!h.gone.empty() && (h.work.kind == LogKind::Playlist || h.gone.size() + n > kSyncGoneMost))
            break;
        for (; n; n--) {
            const SyncWork w = work_[next_];
            SwapItem i;
            went(next_);
            out.push_back(!o_.drop(w, i));
            h.works.push_back(w);
            h.gone.push_back(std::move(i));
        }
    }
    std::string song;
    for (size_t k = 0; k < h.gone.size(); k++) {
        const SyncWork& w = h.works[k];
        const std::string& name = h.gone[k].pair.from;
        song = w.with == SyncWith::None ? name : song;
        h.gone[k].with = w.with == SyncWith::Folder                              ? dir_of(name) + "/"
                         : w.with == SyncWith::Song && k && h.works[k - 1].tie ? song
                                                                               : std::string();
    }
    leave(h, std::move(out), "changed");
    if (!h.gone.empty())
        ready_.push_back(std::move(h));
}

void SyncGet::leave(Head& h, std::vector<bool> out, const char* text)
{
    std::set<std::string> songs;
    for (size_t k = 0; k < h.works.size(); k++)
        if (out[k] && h.works[k].with == SyncWith::None)
            songs.insert({h.gone[k].pair.from, dir_of(h.gone[k].pair.from) + "/"});
    Head go;
    for (size_t k = 0; k < h.works.size(); k++) {
        const SyncWork& w = h.works[k];
        if (!out[k] && (h.gone[k].with.empty() || !songs.count(h.gone[k].with))) {
            go.works.push_back(w);
            go.gone.push_back(std::move(h.gone[k]));
            continue;
        }
        miss(h.gone[k].pair.from, 0, text);
        if (w.with == SyncWith::None)
            folders_[folder(w)].left = true;
    }
    h.works = std::move(go.works);
    h.gone = std::move(go.gone);
}

void SyncGet::sides(Head& h, int64_t now)
{
    std::map<uint64_t, size_t> in;
    for (const SyncWork& w : h.works)
        in[folder(w)] += w.with == SyncWith::None;
    std::vector<bool> out;
    for (const SyncWork& w : h.works)
        out.push_back(w.with == SyncWith::Folder && folders_[folder(w)].left);
    leave(h, std::move(out), "changed");
    Head go, later;
    for (size_t k = 0; k < h.works.size(); k++) {
        const SyncWork& w = h.works[k];
        Head& to = w.with == SyncWith::Folder && folders_[folder(w)].songs > in[folder(w)] ? later : go;
        to.works.push_back(w);
        to.gone.push_back(std::move(h.gone[k]));
    }
    h.works = std::move(go.works);
    h.gone = std::move(go.gone);
    if (later.works.empty())
        return;
    later.work = h.work;
    later.at = now + kSyncHeldMs;
    in_use_.push_back(std::move(later));
}

void SyncGet::went_away(const SyncBack& b)
{
    Head h = std::move(cur_), busy;
    finish();
    taken_ += (size_t)b.size;
    alone_ = b.size ? 0 : alone_;
    auto in = [](const std::vector<uint64_t>& v, uint64_t k) { return std::find(v.begin(), v.end(), k) != v.end(); };
    Head left;
    for (size_t k = 0; k < h.works.size(); k++) {
        const SyncWork& w = h.works[k];
        const uint64_t name = hash64(h.gone[k].pair.from);
        Head* to = in(b.busy, name) ? &busy : in(b.unfit, name) ? &left : nullptr;
        if (to) {
            to->works.push_back(w);
            to->gone.push_back(std::move(h.gone[k]));
        } else if (w.with == SyncWith::None && w.kind == LogKind::File) {
            folders_[folder(w)].songs--;
        }
    }
    leave(left, std::vector<bool>(left.works.size(), true), "changed");
    if (busy.works.empty())
        return;
    busy.work = h.work;
    behind_ = true;
    in_use_.push_back(std::move(busy));
}

void SyncGet::fail_gone(uint8_t code, const std::string& text)
{
    Head h = std::move(cur_);
    finish();
    probe_ = false;
    for (size_t k = 0; k < h.works.size(); k++) {
        miss(h.gone[k].pair.from, code, text);
        folders_[folder(h.works[k])].left = true;
    }
}

void SyncGet::confirmed(const std::vector<bool>& absent)
{
    if (st_ != St::Asking)
        return;
    Head h = std::move(cur_);
    std::vector<bool> out;
    size_t at = 0;
    finish();
    moved_ = true;
    for (const SyncWork& w : h.works) {
        const bool asked = w.own && !w.stamp;
        out.push_back(asked && (at >= absent.size() || !absent[at]));
        at += asked;
    }
    leave(h, std::move(out), "changed");
    if (h.gone.empty())
        return;
    cur_ = std::move(h);
    cur_.sure = true;
    hand();
}

bool SyncGet::let(SyncPass& p)
{
    std::vector<SyncWork> gone;
    std::copy_if(cur_.works.begin(), cur_.works.end(), std::back_inserter(gone),
                 [](const SyncWork& w) { return w.step == SyncStep::Remove; });
    const char* no = gone.empty() ? nullptr : o_.let(gone);
    if (!no) {
        p.page = gone.empty() ? 0 : o_.page;
        return true;
    }
    miss(cur_.list ? cur_.list->list : cur_.entry.item.name, proto::err::busy, no);
    failed_ += gone.size() - 1;
    cur_.works.erase(std::remove_if(cur_.works.begin(), cur_.works.end(),
                                    [](const SyncWork& w) { return w.step == SyncStep::Remove; }),
                     cur_.works.end());
    if (cur_.list) {
        std::vector<ListRowIn>& r = cur_.list->rows;
        r.erase(std::remove_if(r.begin(), r.end(), [](const ListRowIn& x) { return x.gone(); }), r.end());
        cur_.list->losses = false;
    } else if (cur_.marks) {
        std::vector<MarkIn>& m = cur_.marks->marks;
        m.erase(std::remove_if(m.begin(), m.end(), [](const MarkIn& x) { return x.entry.item.flags & kLogGone; }),
                m.end());
        cur_.marks->losses = o_.under != 0;
    }
    return !cur_.works.empty();
}

bool SyncGet::pick(size_t& i, int64_t now)
{
    if (stuck_) {
        if (next_ < work_.size() && sync_store_kind(work_[next_].kind)) {
            for (; store_next_ < store_end_; store_next_++)
                park(store_next_);
            store_next_ = next_;
            while (next_ < work_.size() && sync_store_kind(work_[next_].kind))
                next_++;
            store_end_ = next_;
        }
        if (next_ == work_.size() || full()) {
            if (probe_ || !last() || st_ != St::None || now < stuck_at_ || !stores_left())
                return false;
            i = store();
            return true;
        }
    } else if (stores_left()) {
        i = store();
        return true;
    }
    i = next_;
    return next_ < work_.size() && !full();
}

void SyncGet::went(size_t i)
{
    bool store = back_.erase(i) != 0;
    if (!store && store_next_ < store_end_ && i == store_next_) {
        store = true;
        store_next_++;
    }
    if (!store)
        next_++;
    probe_ = probe_ || (stuck_ && store);
}

void SyncGet::park(size_t i) { back_.insert(i); }

void SyncGet::give_up()
{
    size_t left = back_.size() + (store_end_ - store_next_) + (full() ? work_.size() - next_ : 0);
    for (Head& h : std::exchange(in_use_, {})) {
        for (const SwapItem& i : h.gone)
            miss(i.pair.from, proto::err::busy, "in use");
        if (h.gone.empty())
            miss(h.list            ? h.list->list
                 : h.names.empty() ? h.entry.item.name
                                   : h.names[0].pair.to,
                 proto::err::busy, "in use");
    }
    if (left)
        miss("", proto::err::busy, "in use");
    failed_ += left ? left - 1 : 0;
    next_ = work_.size();
    store_next_ = store_end_;
    back_.clear();
    stuck_ = false;
}

bool SyncGet::full() const
{
    if (next_ == work_.size() || !sync_mark_kind(work_[next_].kind) || sync_list_kind(work_[next_].kind) ||
        (size_t)std::count_if(in_use_.begin(), in_use_.end(), [](const Head& h) { return h.marks != nullptr; }) <
            kSyncGroupsAhead)
        return false;
    const SyncWork& w = work_[next_];
    const size_t most = sync_marks_max(w.kind);
    size_t asked = 0, room = 0;
    for (const auto& x : heads_)
        asked += together(work_[x.second], w);
    for (const Head& h : ready_)
        room += h.marks && h.fits() && together(h.work, w) ? most - std::min(most, h.marks->marks.size()) : 0;
    return asked >= (room || !asked ? room : most);
}

bool SyncGet::ahead(const SyncWork& w) const
{
    if (w.step == SyncStep::Remove && (w.kind == LogKind::File || w.kind == LogKind::Playlist))
        return heads_.empty() && ready_.empty();
    if (w.step == SyncStep::Rename || sync_mark_kind(w.kind))
        return heads_.size() < kSyncMarksAhead && ready_.size() < kSyncGroupsAhead;
    return heads_.size() + ready_.size() < kSyncEntriesAhead;
}

void SyncGet::start(Head h, int64_t now)
{
    bool pick = h.work.kind == LogKind::Setting && h.entry.item.name.compare(0, 2, "eq") == 0;
    if (h.big) {
        fprintf(stderr, "funeos: sync: playlist %s not taken: %s\n", h.list->list.c_str(), strerror(EFBIG));
        miss(h.list->list, proto::err::tooBig, "playlist full");
        return;
    }
    if (h.cut || (sync_own_kind(h.work.kind) && o_.newer(h.work, h.entry))) {
        miss(h.list ? h.list->list : h.entry.item.name, 0, "changed");
        return;
    }
    if (pick && std::any_of(in_use_.begin(), in_use_.end(), [](const Head& x) { return sync_text_kind(x.work.kind); })) {
        h.at = now + kSyncHeldMs;
        in_use_.push_back(std::move(h));
        return;
    }
    if (!h.gone.empty()) {
        sides(h, now);
        h.sure = false;
        if (h.gone.empty())
            return;
    }
    cur_ = std::move(h);
    hand();
}

void SyncGet::hand()
{
    id_ = o_.id();
    SyncPass p;
    p.id = id_;
    p.area = cur_.work.at == SyncAt::Area;
    p.storage = o_.storage(cur_.work.at);
    p.under = o_.under;
    p.seen = o_.seen;
    p.run = o_.run;
    if (cur_.gone.empty() && cur_.work.kind != LogKind::File && !let(p)) {
        finish();
        return;
    }
    if (cur_.art) {
        hand_store(p);
    } else if (!cur_.gone.empty()) {
        if (!hand_gone(p))
            return;
    } else if (!cur_.names.empty()) {
        st_ = St::Sealed;
        p.what = SyncHand::Names;
        p.names = cur_.names;
    } else if (cur_.many()) {
        st_ = St::Sealed;
        p.what = SyncHand::Take;
        (cur_.list ? cur_.list->took : cur_.marks->took).again();
        (cur_.list ? cur_.list->look : cur_.marks->look).reset();
        (cur_.list ? cur_.list->had : cur_.marks->had) = o_.had(cur_.work);
        (cur_.list ? cur_.list->seen : cur_.marks->seen) = o_.seen;
        p.list = cur_.list;
        p.marks = cur_.marks;
    } else {
        bool own = sync_own_kind(cur_.work.kind);
        st_ = own ? St::Sealed : St::Offered;
        p.what = own ? SyncHand::Own : SyncHand::Offer;
        p.data = cur_.data;
        p.entry = cur_.entry;
        p.own = cur_.work.own;
        if (!own && cur_.work.step != SyncStep::Add && !hand_file(p)) {
            finish();
            return;
        }
    }
    o_.desk->pass(std::move(p));
}

bool SyncGet::hand_file(SyncPass& p)
{
    const SyncWork& w = cur_.work;
    const bool replace = w.step == SyncStep::Replace;
    if (!o_.mine(w, p.mine)) {
        miss(cur_.entry.item.name, 0, "changed");
        return false;
    }
    if (const char* no = replace ? o_.let({w}) : nullptr) {
        miss(cur_.entry.item.name, 0, no);
        return false;
    }
    p.replace = replace;
    p.own = w.own;
    p.page = std::max(o_.page, 1u);
    if (!replace) {
        p.what = SyncHand::Time;
        st_ = St::Sealed;
    }
    return true;
}

bool SyncGet::hand_gone(SyncPass& p)
{
    if (const char* no = o_.let(cur_.works)) {
        fail_gone(proto::err::busy, no);
        return false;
    }
    SyncNames ask;
    for (size_t k = 0; k < cur_.works.size() && !cur_.sure; k++)
        if (cur_.works[k].own && !cur_.works[k].stamp)
            ask.push_back({cur_.works[k].kind, cur_.gone[k].pair.from});
    if (!ask.empty()) {
        st_ = St::Asking;
        o_.confirm(std::move(ask));
        return false;
    }
    st_ = St::Sealed;
    p.what = SyncHand::Gone;
    p.names = cur_.gone;
    p.page = o_.page;
    return true;
}

void SyncGet::hand_store(SyncPass& p)
{
    ArtIn& in = *cur_.art;
    bool want = cur_.work.kind != LogKind::ArtBlock && !cur_.bytes && !(cur_.entry.item.flags & kLogGone);
    in.took.again();
    in.took.want = in.want = want;
    in.entry = cur_.entry;
    in.data = cur_.bytes;
    in.card = o_.storage(SyncAt::Card);
    in.internal = o_.storage(SyncAt::Area);
    in.under = o_.under;
    st_ = want ? St::Offered : St::Sealed;
    p.what = want ? SyncHand::Want : SyncHand::Store;
    p.area = in.area;
    p.storage = 0;
    p.art = cur_.art;
}

void SyncGet::stop()
{
    if (done_)
        return;
    done_ = true;
    if (st_ != St::None && st_ != St::Sealed && st_ != St::Asking)
        drop(false);
    o_.desk->pass(SyncHand::Rest, 0);
    finish();
}

void SyncAsks::shut()
{
    if (uint32_t was = std::exchange(id_, 0))
        o_.desk->pass(SyncHand::Shut, was);
    fd_ = -1;
}

void SyncAsks::start()
{
    SyncFound f;
    const SyncAsk& a = asks_[at_];
    if (!o_.find(a, f))
        return next(false);
    id_ = o_.id();
    seq_ = o_.seq();
    size_ = f.entry.item.size;
    mtime_ = f.entry.item.mtime;
    hashed_ = 0;
    hash_.reset();
    mine_.clear();
    theirs_.clear();
    SyncPass p;
    p.what = SyncHand::Look;
    p.id = id_;
    p.area = f.area;
    p.entry = std::move(f.entry);
    o_.desk->pass(std::move(p));
    cut_ = !o_.send(sync_get_frame({SyncWants::Data, LogKind::File, a.key, a.theirs, size_}, seq_)) || cut_;
}

void SyncAsks::next(bool answered)
{
    if (answered)
        same_[asks_[at_]] = mine_ == theirs_;
    else
        failed_.push_back(asks_[at_]);
    shut();
    seq_ = 0;
    at_++;
    moved_ = true;
}

void SyncAsks::told(const SyncBack& b)
{
    if (!id_ || b.id != id_)
        return;
    if (b.what == SyncTell::File && b.size == size_ && b.mtime >> 1 == mtime_ >> 1)
        fd_ = b.fd;
    else
        next(false);
}

bool SyncAsks::gave(const LinkFrame& f)
{
    SyncGave g;
    if (!sync_gave_parse(f, g))
        return false;
    if (!id_ || f.seq != seq_)
        return true;
    moved_ = true;
    if (g.no != SyncWhy::None || !g.end || g.size != size_ || g.offset != size_ || g.sha.size() != 32) {
        next(false);
        return true;
    }
    theirs_ = std::move(g.sha);
    return true;
}

void SyncAsks::read_some()
{
    std::vector<uint8_t> buf(65536);
    for (uint64_t went = 0; hashed_ < size_ && went < kSyncHashStep;) {
        ssize_t n = pread(fd_, buf.data(), (size_t)std::min<uint64_t>(buf.size(), size_ - hashed_), (off_t)hashed_);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return next(false);
        hash_.add(buf.data(), (size_t)n);
        hashed_ += (uint64_t)n;
        went += (uint64_t)n;
    }
    uint8_t h[32];
    if (hashed_ < size_)
        return;
    if (!hash_.end(h))
        return next(false);
    mine_.assign((const char*)h, sizeof h);
}

void SyncAsks::step(bool go, bool read)
{
    if (done_ || !go)
        return;
    if (!o_.page() || at_ == asks_.size()) {
        shut();
        done_ = true;
        return;
    }
    if (!id_)
        start();
    if (read && id_ && fd_ >= 0 && mine_.empty())
        read_some();
    if (id_ && !mine_.empty() && !theirs_.empty())
        next(true);
}

}
