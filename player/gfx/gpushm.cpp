#include "gpudev.h"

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

namespace fd {

namespace gp = glproto;

static_assert(board::kGlUpSpans >= (int)(kGlMaxDraws * kGlSrcs), "a tail entry for every source a frame samples");
static_assert(board::kGlBufKb > 0, "a shm file board sizes the tmpfs its buffer files live in");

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
    if (!e && fallocate(rw, 0, 0, (off_t)bytes) != 0)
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

bool span_touch(Rect a, Rect b) { return a.x0 <= b.x1 && b.x0 <= a.x1 && a.y0 <= b.y1 && b.y0 <= a.y1; }

int64_t span_gap(Rect a, Rect b)
{
    return std::max({0, a.x0 - b.x1, b.x0 - a.x1}) + std::max({0, a.y0 - b.y1, b.y0 - a.y1});
}

}

void SlotTable::span_join(Rec& b, Rect r)
{
    while (!r.empty()) {
        int at = -1;
        for (int i = 0; i < b.nsp && at < 0; i++)
            if (span_touch(b.sp[i], r))
                at = i;
        if (at < 0 && b.nsp < kGpuBands) {
            b.sp[b.nsp++] = r;
            return;
        }
        if (at < 0) {
            at = 0;
            for (int i = 1; i < b.nsp; i++)
                if (span_gap(b.sp[i], r) < span_gap(b.sp[at], r))
                    at = i;
        }
        r = r.unite(b.sp[at]);
        b.sp[at] = b.sp[--b.nsp];
    }
}

void SlotTable::span_add(Rec& b, Rect r, int fold)
{
    r = span_fold(r, fold).intersect(Rect{0, 0, b.w, fold ? fold + 2 : b.h});
    if (r.empty())
        return;
    span_join(b, Rect{r.x0 + b.ox, r.y0 + b.oy, r.x1 + b.ox, r.y1 + b.oy});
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
    span_join(b, Rect{b.ox, b.oy, b.ox + b.w, b.oy + b.h});
}

void SlotTable::respan(const gp::Span* s, size_t n)
{
    for (size_t i = 0; i < n; i++)
        for (Slot& sl : slots_)
            for (int j = 0; j < sl.n; j++)
                if (sl.b[j].id == s[i].id)
                    span_join(sl.b[j], Rect{s[i].x0, s[i].y0, s[i].x1, s[i].y1});
}

void SlotTable::span_emit(const GlFrameCmd& c)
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
    auto emit = [&](const Rec& r, Rect s) {
        if (2 * (s.x1 - s.x0) > r.w || s.y1 - s.y0 < 16) {
            s.x0 = r.ox;
            s.x1 = r.ox + r.w;
        }
        t.s[t.n++] = gp::Span{r.id, (uint16_t)s.y0, (uint16_t)s.y1, (uint16_t)s.x0, (uint16_t)s.x1};
    };
    for (int i = 0; i < ns; i++) {
        Rec& r = *src[i];
        if (r.nsp - 1 <= room) {
            room -= r.nsp - 1;
            for (int k = 0; k < r.nsp; k++)
                emit(r, r.sp[k]);
        } else {
            Rect hull;
            for (int k = 0; k < r.nsp; k++)
                hull = hull.unite(r.sp[k]);
            emit(r, hull);
        }
        r.nsp = 0;
    }
}

const gp::Spans& SlotTable::tail() const { return tail_; }

void GlClient::set_tail(const gp::Spans* t) { tail_ = t; }

bool GlClient::send_spans(const gp::Frame& f, size_t n)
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
    if (k > (uint32_t)board::kGlUpSpans || !gp::spans_ok(f, (const unsigned char*)t, tn, info_of))
        return false;
    iovec io[2] = {{const_cast<gp::Frame*>(&f), n}, {const_cast<void*>(t), tn}};
    msghdr h{};
    h.msg_iov = io;
    h.msg_iovlen = 2;
    ssize_t r;
    do
        r = cfg_.sock_send(sock_, &h, MSG_DONTWAIT | MSG_NOSIGNAL);
    while (r < 0 && errno == EINTR);
    if (r == (ssize_t)(n + tn))
        return true;
    if (r < 0)
        send_errno_ = errno;
    if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK)
        fail(GlFault::Exit, std::string("send: ") + strerror(errno));
    return false;
}

void GpuDevice::gpu_spans_open()
{
    tails_.reserve(kGlInFlight);
    tails_out_.reserve(kGlInFlight);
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
}

}
