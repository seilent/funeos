#include "present.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

#include "../core/log.h"
#include "../core/logevent.h"
#include "../core/memledger.h"

namespace fd {

namespace gp = glproto;

static_assert(board::kGlUpSpans >= (int)(kGlMaxDraws * kGlSrcs), "a tail entry for every source a frame samples");
static_assert(board::kGlBufKb > 0, "a shm file board sizes the tmpfs its buffer files live in");
constexpr long kWordFloorKb = 12288;
constexpr size_t kGpuShorts = 64;
static_assert(!gp::kPackWords || kWordFloorKb >= board::kAheadFloorKb, "a title word leaves free what a cover leaves");

bool ShmFile::attach(const char* dir)
{
    constexpr unsigned long kTmpfs = 0x01021994;
    dir_ = dir;
    struct stat d{};
    if (lstat(dir, &d) != 0 || !S_ISDIR(d.st_mode) || d.st_uid != 0 || (d.st_mode & 077)) {
        fprintf(stderr, "funeos: gl buffer dir %s is not a root owned 0700 directory\n", dir);
        return false;
    }
    struct statfs s{};
    if (statfs(dir, &s) != 0) {
        fprintf(stderr, "funeos: gl buffer dir %s: %s\n", dir, strerror(errno));
        return false;
    }
    unsigned long long kb = (unsigned long long)s.f_blocks * (unsigned long long)s.f_bsize / 1024;
    if ((unsigned long)s.f_type != kTmpfs || kb < (unsigned long long)board::kGlBufKb) {
        fprintf(stderr, "funeos: gl buffer dir %s is type 0x%lx of %llu KiB, not a tmpfs of %ld KiB\n", dir,
                (unsigned long)s.f_type, kb, board::kGlBufKb);
        return false;
    }
    return true;
}

bool ShmFile::make(GpuBuf& b, int w, int h, GpuUse use)
{
    b.w = w;
    b.h = h;
    b.pitch = (uint32_t)w * 4;
    uint64_t bytes = (uint64_t)b.pitch * (uint64_t)h;
    if (use == GpuUse::Target || use == GpuUse::Group) {
        b.size = bytes;
        return true;
    }
    bool dump = use == GpuUse::Dump;
    b.size = dump ? bytes : 2 * bytes;
    char path[256];
    snprintf(path, sizeof path, "%s/gl-%d-%u", dir_.c_str(), (int)getpid(), made_++);
    int rw = ::open(path, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (rw < 0) {
        fprintf(stderr, "funeos: gl buffer %s: %s\n", path, strerror(errno));
        return false;
    }
    char self[32];
    snprintf(self, sizeof self, "/proc/self/fd/%d", rw);
    int ro = dump ? -1 : ::open(self, O_RDONLY | O_CLOEXEC);
    int e = !dump && ro < 0 ? errno : 0;
    unlink(path);
    if (!e && ftruncate(rw, (off_t)bytes) != 0)
        e = errno;
    bool later = gp::kPackWords && (use == GpuUse::Word || use == GpuUse::Book);
    if (!e && !later && fallocate(rw, 0, 0, (off_t)bytes) != 0)
        e = errno;
    void* p = e || dump ? nullptr : mmap(nullptr, (size_t)bytes, PROT_READ | PROT_WRITE, MAP_SHARED, rw, 0);
    if (!e && p == MAP_FAILED)
        e = errno;
    if (!dump || e)
        ::close(rw);
    if (e) {
        fprintf(stderr, "funeos: gl buffer %s of %llu bytes: %s\n", path, (unsigned long long)bytes, strerror(e));
        if (ro >= 0)
            ::close(ro);
        return false;
    }
    b.px = (uint32_t*)p;
    b.fd = dump ? rw : ro;
    return true;
}

void ShmFile::free(GpuBuf& b)
{
    if (b.px)
        munmap(b.px, (size_t)b.pitch * (size_t)b.h);
    b.px = nullptr;
    if (b.fd >= 0)
        ::close(b.fd);
    b.fd = -1;
}

namespace {

Rect span_fold(Rect r, int fold)
{
    if (!fold || r.empty())
        return r;
    int y0 = INT_MAX, y1 = INT_MIN;
    for (int lane = 0; lane < 4; lane++) {
        int a = std::max(r.y0 - lane * fold + 1, 0), b = std::min(r.y1 - lane * fold + 1, fold + 2);
        if (a < b) {
            y0 = std::min(y0, a);
            y1 = std::max(y1, b);
        }
    }
    return y0 < y1 ? Rect{r.x0, y0, r.x1, y1} : Rect{};
}

uint8_t span_lanes(Rect r, int fold)
{
    if (!fold)
        return 0xF;
    uint8_t lanes = 0;
    for (int lane = 0; lane < 4; lane++)
        if (std::max(r.y0 - lane * fold + 1, 0) < std::min(r.y1 - lane * fold + 1, fold + 2))
            lanes |= (uint8_t)(1 << lane);
    return lanes;
}

bool span_touch(Rect a, Rect b) { return a.x0 <= b.x1 && b.x0 <= a.x1 && a.y0 <= b.y1 && b.y0 <= a.y1; }

Rect span_wide(Rect s, int ox, int w)
{
    if (2 * (s.x1 - s.x0) > w || s.y1 - s.y0 < 16) {
        s.x0 = ox;
        s.x1 = ox + w;
    }
    return s;
}

bool same_part(const gp::Span& a, const gp::Span& b)
{
    return a.id == b.id && a.top == b.top && (a.steps != 0) == (b.steps != 0);
}

int64_t span_gap(Rect a, Rect b)
{
    return std::max({0, a.x0 - b.x1, b.x0 - a.x1}) + std::max({0, a.y0 - b.y1, b.y0 - a.y1});
}

}

void SlotTable::span_join(Rec& b, Rect r, uint8_t lanes)
{
    while (!r.empty()) {
        int at = -1;
        for (int i = 0; i < b.nsp && at < 0; i++)
            if (b.lanes[i] == lanes && span_touch(b.sp[i], r))
                at = i;
        if (at < 0 && b.nsp < kGpuBands) {
            b.sp[b.nsp] = r;
            b.lanes[b.nsp++] = lanes;
            return;
        }
        if (at < 0) {
            at = 0;
            for (int i = 1; i < b.nsp; i++)
                if (span_gap(b.sp[i], r) < span_gap(b.sp[at], r))
                    at = i;
        }
        r = r.unite(b.sp[at]);
        lanes |= b.lanes[at];
        b.sp[at] = b.sp[--b.nsp];
        b.lanes[at] = b.lanes[b.nsp];
    }
}

void SlotTable::span_add(Rec& b, Rect r, int fold)
{
    uint8_t lanes = span_lanes(r, fold);
    r = span_fold(r, fold).intersect(Rect{0, 0, b.wide(), fold ? fold + 2 : b.pw ? b.ph : b.h});
    if (r.empty())
        return;
    span_join(b, Rect{r.x0 + b.ox, r.y0 + b.oy, r.x1 + b.ox, r.y1 + b.oy}, lanes);
}

void SlotTable::span_clear(Rec& b) { b.nsp = 0; }

void SlotTable::spans(int slot, Rect dirty, const Rect* paid, int fold)
{
    if (slot < 1 || slot > (int)slots_.size() || slots_[slot - 1].writing < 0)
        return;
    Slot& sl = slots_[slot - 1];
    for (int j = 0; j < sl.n; j++) {
        if (!sl.both && j != sl.writing)
            continue;
        span_add(sl.b[j], dirty, fold);
        if (paid)
            span_add(sl.b[j], paid->intersect(sl.wbase[j]), fold);
    }
}

void SlotTable::span_ring(int slot, int j)
{
    Rec& b = slots_[slot - 1].b[j];
    span_join(b, Rect{b.ox, b.oy, b.ox + b.w, b.oy + b.h}, 0xF);
}

void SlotTable::picture(int slot, int w, int h)
{
    for (int j = 0; bound(slot) && j < slots_[slot - 1].n; j++) {
        Rec& b = slots_[slot - 1].b[j];
        if (b.pw != w || b.ph != h)
            span_clear(b);
        b.pw = w;
        b.ph = h;
    }
}

int SlotTable::pitch(int slot, int w)
{
    Slot& sl = slots_[slot - 1];
    Rec& b = sl.b[sl.writing];
    return b.stride = gp::pic_pitch(gp::pic_steps(w, 1), b.w);
}

void SlotTable::respan(const gp::Span* s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        bool held = false;
        for (Slot& sl : slots_)
            for (int j = 0; j < sl.n; j++)
                if (Rec& b = sl.b[j]; b.id == s[i].id) {
                    Rect r{s[i].x0, s[i].y0, s[i].x1, s[i].y1};
                    if (b.stacked)
                        r = r.intersect(Rect{b.ox, b.oy, b.ox + b.pw, b.oy + b.ph});
                    span_join(b, r, s[i].lanes);
                    held = true;
                }
        if (!held && std::find(given_.begin(), given_.end(), s[i].id) == given_.end())
            wipe_.push_back(s[i]);
    }
}

void SlotTable::missed(const gp::Missed& m, int n, bool kept)
{
    constexpr int kMissedLines = 32;
    static int lines = 0;
    if (!kept) {
        redirty(&m.s.id, 1);
        respan(&m.s, 1);
    }
    if (!kept && n != 1)
        return;
    int key = 0;
    uint32_t layer = 0, version = 0;
    for (const Slot& sl : slots_)
        for (int j = 0; sl.on && j < sl.n; j++)
            if (const Rec& b = sl.b[j]; b.id == m.s.id && (!b.stacked || b.oy == (int)m.s.top)) {
                key = b.slot;
                layer = b.layer;
                version = b.version;
            }
    if (kept && key && m.err == gp::kNoMemory && shorts_.size() < kGpuShorts)
        shorts_.push_back({key, version});
    if (lines++ >= kMissedLines)
        return;
    fprintf(stderr, "funeos: gl upload missed: buffer %u key %d layer %u rows %d to %d, gl 0x%x, %s\n", m.s.id, key,
            layer, m.s.y0, m.s.y1, m.err,
            kept ? "not sent again until its next rows are taken" : "sent again");
}

void SlotTable::wipe(int slot)
{
    if (!bound(slot))
        return;
    const Slot& sl = slots_[slot - 1];
    for (int j = 0; j < sl.n; j++)
        if (const Rec& b = sl.b[j]; b.px && b.stride > 0 && b.w > 0) {
            uint64_t rows = std::min<uint64_t>(b.bytes / ((uint64_t)b.stride * sizeof(uint32_t)), UINT16_MAX);
            if (rows)
                wipe_.push_back(gp::Span{b.id, 0, (uint16_t)rows, 0, (uint16_t)b.w, 0xF});
        }
}

void SlotTable::wipe_fit(const Rec& b)
{
    wipe_.erase(std::remove_if(wipe_.begin(), wipe_.end(),
                               [&](const gp::Span& w) { return w.id == b.id && (w.steps != 0) != b.stacked; }),
                wipe_.end());
}

void SlotTable::wipe_drop(uint32_t id)
{
    wipe_.erase(std::remove_if(wipe_.begin(), wipe_.end(), [id](const gp::Span& w) { return w.id == id; }),
                wipe_.end());
    given_.push_back(id);
}

void SlotTable::given_clear() { given_.clear(); }

int SlotTable::wipe_take(int room, int64_t& left)
{
    int n = 0;
    while (!wipe_.empty() && room > 0 && left > 0 && (int)tail_.n < board::kGlUpSpans) {
        gp::Span& w = wipe_.front();
        int64_t row = (int64_t)(w.x1 - w.x0) * (int64_t)sizeof(uint32_t);
        int take = row > 0 ? (int)std::min<int64_t>(w.y1 - w.y0, left / row) : 0;
        if (take <= 0)
            break;
        tail_.s[tail_.n++] = gp::Span{w.id, w.y0, (uint16_t)(w.y0 + take), w.x0, w.x1, w.lanes, w.steps, w.top};
        left -= take * row;
        room--;
        n++;
        if (w.y0 + take < w.y1) {
            w.y0 = (uint16_t)(w.y0 + take);
            break;
        }
        wipe_.erase(wipe_.begin());
    }
    return n;
}

void SlotTable::span_emit(const GlFrameCmd& c, uint32_t seq)
{
    gp::Spans& t = tail_;
    t.n = 0;
    Rec* src[kGlMaxDraws * kGlSrcs];
    int ns = 0;
    int parts = 0;
    for (uint32_t d = 0; d < c.count && d < kGlMaxDraws; d++) {
        parts += c.draws[d].op == GlOp::Fill && c.draws[d].src[0] == kGpuPartMark;
        for (int k = 0; k < gl_srcs(c.draws[d].op); k++) {
            Rec* r = used_[d][k];
            if (r && r->dirty && r->nsp && std::find(src, src + ns, r) == src + ns)
                src[ns++] = r;
        }
    }
    int room = board::kGlUpSpans - ns - parts;
    int64_t own = 0;
    auto emit = [&](const Rec& r, Rect s, uint8_t lanes) {
        s = span_wide(s, r.ox, r.wide());
        own += (int64_t)(s.y1 - s.y0) * (s.x1 - s.x0) * (int64_t)sizeof(uint32_t);
        t.s[t.n++] = r.span(s, lanes);
    };
    for (int i = 0; i < ns; i++) {
        Rec& r = *src[i];
        if (r.nsp - 1 <= room) {
            room -= r.nsp - 1;
            for (int k = 0; k < r.nsp; k++)
                emit(r, r.sp[k], r.lanes[k]);
        } else {
            Rect hull;
            uint8_t lanes = 0;
            for (int k = 0; k < r.nsp; k++) {
                hull = hull.unite(r.sp[k]);
                lanes |= r.lanes[k];
            }
            emit(r, hull, lanes);
        }
        r.nsp = 0;
    }
    for (uint32_t d = 0; d < c.count && d < kGlMaxDraws; d++)
        for (int k = 0; k < gl_srcs(c.draws[d].op); k++)
            if (Rec* r = used_[d][k]; r && std::find(src, src + ns, r) == src + ns)
                src[ns++] = r;
    int64_t left = board::kGpuUpTick - own;
    wipe_take(board::kGlUpSpans - parts - (int)t.n, left);
    int64_t more = std::exchange(once_unseen_, false) && ahead_cap_ > 0 ? board::kGpuUpTick : 0;
    span_undrawn(src, ns, std::min<int64_t>(ahead_cap_, left), board::kGlUpSpans - parts - (int)t.n, seq,
                 std::exchange(once_, 0), more);
}

void SlotTable::span_undrawn(Rec* const* drawn, int nd, int64_t left, int room, uint32_t seq, int first,
                             int64_t more)
{
    gp::Spans& t = tail_;
    left += more;
    for (size_t a = 0; a <= ahead_.size() && room > 0; a++) {
        int slot = a ? ahead_[a - 1] : first;
        left -= a == 1 ? more : 0;
        if (!bound(slot))
            continue;
        Slot& sl = slots_[slot - 1];
        const Rec *up = sl.cur >= 0 ? &sl.b[sl.cur] : nullptr, *part = sl.band >= 0 ? &sl.b[sl.band] : nullptr;
        bool twin = up && part && up->whole && up->layer == part->layer && up->version == part->version;
        int from = a ? 0 : std::max(part && !twin ? sl.band : sl.cur, 0), n = a || !more || twin ? sl.n : 1;
        for (int j = 0; j < n && left > 0 && room > 0; j++) {
            Rec& r = sl.b[(from + j) % sl.n];
            if (!r.nsp || std::find(drawn, drawn + nd, &r) != drawn + nd)
                continue;
            int ix[kGpuBands];
            Rect sp[kGpuBands];
            uint8_t ln[kGpuBands];
            for (int k = 0; k < r.nsp; k++)
                ix[k] = k;
            std::sort(ix, ix + r.nsp, [&](int p, int q) { return r.sp[p].y0 < r.sp[q].y0; });
            for (int k = 0; k < r.nsp; k++) {
                sp[k] = r.sp[ix[k]];
                ln[k] = r.lanes[ix[k]];
            }
            std::copy(sp, sp + r.nsp, r.sp);
            std::copy(ln, ln + r.nsp, r.lanes);
            int sent = 0;
            for (; sent < r.nsp && left > 0 && room > 0; sent++) {
                Rect s = span_wide(r.sp[sent], r.ox, r.wide());
                int64_t row = (int64_t)(s.x1 - s.x0) * (int64_t)sizeof(uint32_t);
                int take = (int)std::min<int64_t>(s.y1 - s.y0, left / row);
                if (take <= 0)
                    break;
                t.s[t.n++] = r.span(Rect{s.x0, s.y0, s.x1, s.y0 + take}, r.lanes[sent]);
                r.last = seq;
                left -= take * row;
                room--;
                if (take < s.y1 - s.y0) {
                    r.sp[sent].y0 += take;
                    break;
                }
            }
            std::copy(r.sp + sent, r.sp + r.nsp, r.sp);
            std::copy(r.lanes + sent, r.lanes + r.nsp, r.lanes);
            r.nsp -= sent;
        }
    }
}

void SlotTable::ahead(const uint16_t* keys, int n, int64_t cap)
{
    ahead_.assign(keys, keys + n);
    ahead_cap_ = cap;
}

int64_t SlotTable::ahead_cap(int64_t cap) { return std::exchange(ahead_cap_, cap); }

bool SlotTable::ahead_owed() const
{
    if (!wipe_.empty())
        return true;
    for (uint16_t s : ahead_)
        for (int j = 0; bound(s) && j < slots_[s - 1].n; j++)
            if (slots_[s - 1].b[j].nsp)
                return true;
    return false;
}

int64_t SlotTable::span_left(int slot) const
{
    int64_t n = 0;
    for (int j = 0; bound(slot) && j < slots_[slot - 1].n; j++) {
        const Rec& r = slots_[slot - 1].b[j];
        for (int k = 0; k < r.nsp; k++) {
            Rect w = span_wide(r.sp[k], r.ox, r.wide());
            n += (int64_t)(w.y1 - w.y0) * (w.x1 - w.x0) * (int64_t)sizeof(uint32_t);
        }
    }
    return n;
}

int64_t SlotTable::ahead_bytes() const
{
    int64_t n = 0;
    for (uint16_t s : ahead_)
        n += span_left(s);
    return n;
}

bool SlotTable::span_only(uint32_t seq)
{
    tail_.n = 0;
    int64_t left = std::clamp<int64_t>(ahead_cap_, board::kGpuUpTick, gp::kSpanCap);
    int wiped = wipe_take(board::kGlUpSpans, left);
    span_undrawn(nullptr, 0, std::min<int64_t>(ahead_cap_, left), board::kGlUpSpans - wiped, seq);
    return tail_.n > 0;
}

const gp::Spans& SlotTable::tail() const { return tail_; }

void GlClient::set_tail(const gp::Spans* t) { tail_ = t; }

GlRefuse GlClient::send_spans(const void* head, size_t n)
{
    static const uint32_t none = 0;
    const void* t = tail_ ? (const void*)tail_ : (const void*)&none;
    uint32_t k = tail_ ? tail_->n : 0;
    size_t tn = gp::spans_bytes(k);
    auto info_of = [&](uint32_t id) {
        if (!imported(id))
            return gp::BufInfo{};
        const Imp& i = imps_.at(id);
        return gp::BufInfo{i.role, i.w, i.h};
    };
    if (k > (uint32_t)board::kGlUpSpans || !gp::spans_ok((const unsigned char*)t, tn, info_of))
        return GlRefuse::Spans;
    iovec io[2] = {{const_cast<void*>(head), n}, {const_cast<void*>(t), tn}};
    msghdr h{};
    h.msg_iov = io;
    h.msg_iovlen = 2;
    ssize_t r;
    do
        r = cfg_.sock_send(sock_, &h, MSG_DONTWAIT | MSG_NOSIGNAL);
    while (r < 0 && errno == EINTR);
    if (r == (ssize_t)(n + tn))
        return GlRefuse::None;
    return sent_why();
}

GlRefuse GlClient::spans(uint32_t seq)
{
    if (state_ != GlState::Up)
        return GlRefuse::NotUp;
    if (frames_.size() >= kGlInFlight)
        return GlRefuse::Full;
    if (find(seq))
        return GlRefuse::Known;
    if (!tail_ || !tail_->n)
        return GlRefuse::NoTail;
    gp::SpanMsg m;
    m.seq = seq;
    if (GlRefuse r = send_spans(&m, sizeof m); r != GlRefuse::None)
        return r;
    track(seq, now());
    return GlRefuse::None;
}

bool GlClient::missed(const gp::Missed& m)
{
    constexpr int kMissedAsks = 8;
    constexpr int64_t kMissedGapNs = 10000000000;
    if (auto it = imps_.find(m.s.id); it != imps_.end() && it->second.forgetting)
        return true;
    const gp::SpansT<1> one{1, {m.s}};
    auto info_of = [&](uint32_t id) {
        if (!imported(id))
            return gp::BufInfo{};
        const Imp& i = imps_.at(id);
        return gp::BufInfo{i.role, i.w, i.h};
    };
    if (!gp::spans_ok((const unsigned char*)&one, gp::spans_bytes(1), info_of))
        return false;
    auto at = std::find_if(missed_.begin(), missed_.end(), [&](const GlMissed& e) { return same_part(e.m.s, m.s); });
    if (at == missed_.end()) {
        missed_.emplace_back();
        at = missed_.end() - 1;
    }
    gp::Span& s = at->m.s;
    if (!at->n || s.steps != m.s.steps)
        s = m.s;
    s.y0 = std::min(s.y0, m.s.y0);
    s.y1 = std::max(s.y1, m.s.y1);
    s.x0 = std::min(s.x0, m.s.x0);
    s.x1 = std::max(s.x1, m.s.x1);
    s.lanes |= m.s.lanes;
    at->m.err = m.err;
    bool again = std::exchange(at->sent, 0) && m.err == gp::kNoMemory;
    int64_t t = now();
    if (t - std::exchange(at->at, t) > kMissedGapNs) {
        at->n = 0;
        at->kept = false;
    }
    if (at->kept) {
        if (again) {
            missed_out_.push_back(*at);
            missed_out_.back().again = true;
        }
        return true;
    }
    at->kept = ++at->n > kMissedAsks;
    missed_out_.push_back(*at);
    return true;
}

void GlClient::missed_sent(uint32_t seq)
{
    for (uint32_t i = 0; !missed_.empty() && tail_ && i < tail_->n; i++)
        for (GlMissed& e : missed_)
            if (same_part(e.m.s, tail_->s[i]))
                e.sent = seq;
}

void GlClient::missed_done(uint32_t seq)
{
    for (size_t i = missed_.size(); i-- > 0;) {
        GlMissed& e = missed_[i];
        if (!e.sent || e.sent != seq)
            continue;
        if (std::exchange(e.kept, false)) {
            e.n = 0;
            missed_out_.push_back(e);
        }
        missed_.erase(missed_.begin() + (std::ptrdiff_t)i);
    }
}

void GlClient::take_missed(std::vector<GlMissed>& out)
{
    out.insert(out.end(), missed_out_.begin(), missed_out_.end());
    missed_out_.clear();
}

void GpuDevice::gpu_spans_open()
{
    tails_.reserve(kGlInFlight);
    tails_out_.reserve(kGlInFlight);
    if constexpr (gp::kPackWords) {
        words_.th = std::thread([this] { gpu_word_run(); });
        pthread_setname_np(words_.th.native_handle(), "fd-words");
    }
}

void GpuDevice::gpu_word_room(int w, int h)
{
    auto of = std::find_if(pool_.begin(), pool_.end(), [](const PoolBuf& b) { return b.top > 0; });
    if (of == pool_.end() || !words_.th.joinable())
        return;
    bool more = false;
    {
        std::lock_guard<std::mutex> lk(words_.mu);
        for (int half = 0; half < 2; half++) {
            int cols = std::min(((w + half) >> half) + 2, of->w);
            int rows = std::min(((h + half) >> half) + 2, half ? of->logical_h - of->top : of->top);
            size_t need = (size_t)gp::pic_pitch(gp::pic_steps(cols, rows), of->w) * (size_t)rows;
            more = more || need > words_.want[half];
            words_.want[half] = std::max(words_.want[half], need);
        }
    }
    if (more)
        words_.cv.notify_one();
}

bool GpuDevice::gpu_word_short(int cols, int rows, int half) const
{
    size_t lack = words_.lack[half].load(std::memory_order_relaxed);
    if (lack == SIZE_MAX)
        return false;
    auto of = std::find_if(pool_.begin(), pool_.end(), [](const PoolBuf& b) { return b.top > 0; });
    return of != pool_.end() && (size_t)gp::pic_pitch(gp::pic_steps(cols, rows), of->w) * (size_t)rows >= lack;
}

long GpuDevice::gpu_files_left() const
{
    struct statfs s = {};
    bool known = !pool_.empty() && fstatfs(pool_[0].fd, &s) == 0;
    return known ? (long)((uint64_t)s.f_bavail * (uint64_t)s.f_bsize >> 10) : -1;
}

bool GpuDevice::gpu_text_short(const uint32_t* ids, int n)
{
    constexpr int64_t kAgainNs = 500000000;
    const int64_t now = now_ns();
    if (words_.short_at && now - words_.short_at < kAgainNs)
        return true;
    uint64_t need = 0;
    for (const PoolBuf& b : pool_) {
        struct stat st = {};
        uint64_t size = (uint64_t)b.pitch * (uint64_t)b.h;
        if (std::find(ids, ids + n, b.id) != ids + n && fstat(b.fd, &st) == 0)
            need += size - std::min(size, (uint64_t)st.st_blocks * 512);
    }
    const long files = (long)(need >> 10), left = need ? gpu_files_left() : 0;
    need = need * GpuAlloc::kCpuCopies >> 10;
    long ram = need ? mem::available_kb("/proc/meminfo") : -1;
    if ((ram < 0 || ram >= (long)need + kWordFloorKb) && left >= files) {
        words_.short_at = 0;
        return false;
    }
    if (!words_.short_at)
        log_event("funeos: gl word files: no memory for the saver's text in %d of them: %llu KiB more in all, %ld KiB "
                  "available, %ld KiB stay free, files %ld KiB of %ld KiB left\n",
                  n, (unsigned long long)need, ram, kWordFloorKb, files, left);
    words_.short_at = now;
    return true;
}

bool GpuDevice::gpu_book_room(const uint32_t* ids, int n)
{
    uint64_t need = 0;
    for (const PoolBuf& b : pool_) {
        struct stat st = {};
        uint64_t size = (uint64_t)b.pitch * (uint64_t)b.h;
        if (std::find(ids, ids + n, b.id) != ids + n && fstat(b.fd, &st) == 0)
            need += size - std::min(size, (uint64_t)st.st_blocks * 512);
    }
    long files = (long)(need >> 10), all = files * GpuAlloc::kCpuCopies, ram = mem::available_kb("/proc/meminfo");
    long left = gpu_files_left();
    if ((ram < 0 || ram >= all + kWordFloorKb) && left >= files)
        return true;
    log_event("funeos: gl book pages: no room, %ld KiB asked, %ld KiB available, %ld KiB stay free, files %ld KiB of "
              "%ld KiB left\n",
              all, ram, kWordFloorKb, files, left);
    return false;
}

void GpuDevice::gpu_give(uint32_t id)
{
    auto at = std::find_if(pool_.begin(), pool_.end(), [&](const PoolBuf& b) { return b.id == id; });
    if (at == pool_.end())
        return;
    Presenter& s = static_cast<Presenter&>(*this);
    {
        auto lk = s.scan_lock();
        gives_in_.push_back({(size_t)(at - pool_.begin()), Give::Forget});
        giving_++;
    }
    s.scan_wake();
}

bool GpuDevice::gpu_giving()
{
    if (giving_.load() == 0)
        return false;
    static_cast<Presenter&>(*this).scan_wake();
    return true;
}

void GpuDevice::gpu_gives(GlClient& g)
{
    {
        auto lk = static_cast<Presenter&>(*this).scan_lock();
        gives_.insert(gives_.end(), gives_in_.begin(), gives_in_.end());
        gives_in_.clear();
    }
    for (size_t i = 0; i < gives_.size();) {
        Give& w = gives_[i];
        const PoolBuf& b = pool_[w.at];
        if (w.step == Give::Forget && g.forget(b.id))
            w.step = Give::Clear;
        if (w.step == Give::Clear && !g.known(b.id)) {
            if (madvise(b.px, (size_t)b.pitch * (size_t)b.h, MADV_REMOVE) != 0)
                fprintf(stderr, "funeos: gl book page %u keeps its memory: %s\n", b.id, strerror(errno));
            w.step = Give::Import;
        }
        if (w.step == Give::Import && g.import(b.id, b.fd, (uint32_t)b.w, (uint32_t)b.h, b.pitch,
                                               b.opaque ? DRM_FORMAT_XRGB8888 : DRM_FORMAT_ARGB8888, gp::Role::Layer))
            w.step = Give::Ack;
        if (w.step == Give::Ack && g.imported(b.id)) {
            gives_.erase(gives_.begin() + (long)i);
            giving_--;
            continue;
        }
        i++;
    }
}

void GpuDevice::gpu_word_run()
{
    constexpr size_t kPage = kGpuPage / sizeof(uint32_t), kEdges = 3;
    size_t got[2] = {}, want[2] = {}, refused[2] = {};
    std::unique_lock<std::mutex> lk(words_.mu);
    for (;;) {
        words_.cv.wait(lk, [&] { return words_.quit || words_.want[0] > got[0] || words_.want[1] > got[1]; });
        if (words_.quit)
            return;
        std::copy(words_.want, words_.want + 2, want);
        lk.unlock();
        const int64_t t0 = now_ns();
        size_t files = 0;
        for (const PoolBuf& b : pool_)
            files += b.top > 0;
        long need = (long)(files * (want[0] - got[0] + want[1] - got[1]) * sizeof(uint32_t) >> 10);
        long ram = mem::available_kb("/proc/meminfo");
        long left = gpu_files_left(), room = need + (long)(files * kEdges * kGpuPage >> 10);
        bool lack = (ram >= 0 && ram < need + kWordFloorKb) || left < room;
        bool said = refused[0] || refused[1];
        for (int half = 0; half < 2; half++) {
            if (lack && want[half] > got[half])
                refused[half] = std::max(refused[half], want[half]);
            else if (!lack && want[half] >= refused[half])
                refused[half] = 0;
            words_.lack[half].store(refused[half] ? (lack ? got[half] : want[half]) + 1 : SIZE_MAX,
                                    std::memory_order_relaxed);
        }
        if (lack) {
            if (!said)
                log_event("funeos: gl word files: no memory for a word of %zu KiB and %zu KiB half size: %ld KiB more in "
                          "all, %ld KiB available, %ld KiB stay free, files %ld KiB of %ld KiB left\n",
                          want[0] * sizeof(uint32_t) >> 10, want[1] * sizeof(uint32_t) >> 10, need, ram, kWordFloorKb,
                          room, left);
            lk.lock();
            for (int half = 0; half < 2; half++)
                if (words_.want[half] == want[half])
                    words_.want[half] = got[half];
            continue;
        }
        for (const PoolBuf& b : pool_)
            for (int half = 0; b.top > 0 && half < 2; half++) {
                uint32_t* px = b.px + (half ? (size_t)b.top * (size_t)b.w : 0);
                for (size_t i = got[half]; i < want[half]; i += kPage)
                    __atomic_fetch_or(px + i, 0u, __ATOMIC_RELAXED);
                if (got[half] < want[half])
                    __atomic_fetch_or(px + want[half] - 1, 0u, __ATOMIC_RELAXED);
            }
        std::copy(want, want + 2, got);
        log_info("funeos: gl word files hold %zu KiB of a word and %zu KiB of its half size each, %.1f ms\n",
                 got[0] * sizeof(uint32_t) >> 10, got[1] * sizeof(uint32_t) >> 10, (double)(now_ns() - t0) / 1e6);
        lk.lock();
    }
}

void GpuDevice::gpu_word_stop()
{
    if (!words_.th.joinable())
        return;
    {
        std::lock_guard<std::mutex> lk(words_.mu);
        words_.quit = true;
    }
    words_.cv.notify_one();
    words_.th.join();
}

void GpuDevice::gpu_spans_post()
{
    const gp::Spans& t = table_->tail();
    tails_.emplace_back();
    gp::Spans& to = tails_.back();
    to.n = t.n;
    std::copy(t.s, t.s + t.n, to.s);
}

void GpuDevice::gpu_spans_back()
{
    table_->respan(lost_spans_.data(), lost_spans_.size());
    lost_spans_.clear();
    for (const GlMissed& e : missed_spans_)
        table_->missed(e.m, e.n, e.kept);
    missed_spans_.clear();
}

bool GpuDevice::gpu_spans_missed(GlClient& g)
{
    size_t n = missed_spans_.size();
    g.take_missed(missed_spans_);
    auto from = missed_spans_.begin() + (std::ptrdiff_t)n;
    if (std::any_of(from, missed_spans_.end(),
                    [](const GlMissed& e) { return e.m.err == gp::kNoMemory && e.n > 0 && !e.again; }))
        gpu_short_.store(true, std::memory_order_release);
    if (std::any_of(from, missed_spans_.end(), [](const GlMissed& e) { return e.kept && e.m.err == gp::kNoMemory; })) {
        gpu_gave_.store(true, std::memory_order_release);
        if (gpu_book_.load(std::memory_order_acquire))
            static_cast<Presenter&>(*this).scan_event();
    }
    return std::any_of(from, missed_spans_.end(), [](const GlMissed& e) { return !e.kept; });
}

void GpuDevice::gpu_gave_read()
{
    if (!gpu_gave_.exchange(false, std::memory_order_acq_rel))
        return;
    auto lk = static_cast<Presenter&>(*this).scan_lock();
    if (table_)
        gpu_spans_back();
}

void GpuDevice::gpu_spans_swap()
{
    tails_out_.clear();
    tails_out_.swap(tails_);
}

void GpuDevice::gpu_spans_next(GlClient& g, size_t i) { g.set_tail(i < tails_out_.size() ? &tails_out_[i] : nullptr); }

void GpuDevice::gpu_spans_lost(size_t i)
{
    if (i < tails_out_.size())
        lost_spans_.insert(lost_spans_.end(), tails_out_[i].s, tails_out_[i].s + tails_out_[i].n);
}

void GpuDevice::gpu_spans_drop()
{
    tails_.clear();
    lost_spans_.clear();
    missed_spans_.clear();
}

}
