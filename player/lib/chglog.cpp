#include "chglog.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <map>
#include <set>
#include <string_view>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <tuple>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>

#include "../board/board.h"
#include "../core/clock.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../link/library.h"
#include "../net/clock.h"
#include "ident.h"
#include "library.h"
#include "lrc.h"
#include "lrcform.h"
#include "persist.h"
#include "playlists.h"
#include "section.h"
#include "taken.h"
#include "tags.h"
#include "util.h"

namespace fd {

enum class ChgDone : uint8_t { Ok, More, Room, Cap, Stop, Lost, Fail };

namespace {

constexpr char kHeadMagic[6] = {'F', 'D', 'C', 'L', 'H', '1'};
constexpr char kBaseMagic[6] = {'F', 'D', 'C', 'L', 'B', '1'};
constexpr char kTailMagic[6] = {'F', 'D', 'C', 'L', 'T', '1'};
constexpr char kMoreMagic[6] = {'F', 'D', 'C', 'L', 'M', '1'};
constexpr char kPendMagic[6] = {'F', 'D', 'C', 'L', 'P', '1'};
constexpr char kSeenMagic[6] = {'F', 'D', 'C', 'L', 'S', '2'};
constexpr char kSeenOld[6] = {'F', 'D', 'C', 'L', 'S', '1'};
constexpr size_t kFixed = 113, kRecHead = 13, kHeadBytes = 84, kBaseHead = 30, kFileHead = 22, kIdxHead = 20;
constexpr size_t kIdxRow = 12, kTomb = 37, kSeenBytes = 50, kSeenOldBytes = 42, kWindow = 64 * 1024;
constexpr size_t kLogTailMax = 512u << 10, kLogTailHard = 6u << 20, kLogUnknownMax = 1u << 20;
constexpr size_t kTailFile = kFileHead + kLogTailHard + kRecHead + kLogEntryMax + 4, kRowsFlush = 1024;
constexpr size_t kTailKept = kFileHead + kLogTailMax, kTailOld = kFileHead + (1u << 20), kMoreHead = 42;
constexpr size_t kLogPendMax = 4096, kPendBytes = 1u << 20, kLogRemovalsMax = 65536, kLogTombsMax = 131072;
constexpr size_t kLogDropsMax = 64, kAheadMax = 64, kPendRead = kFileHead + kPendBytes;
constexpr uint32_t kSlice = 2048, kStatSlice = 256, kRecMax = 131072;
constexpr size_t kRawSlice = 64;
constexpr size_t kReadSlice = 1u << 20;
constexpr uint64_t kLogCapMin = 16u << 20, kCompactRoom = 1u << 20, kBaseMax = 256u << 20;
constexpr uint64_t kPosMax = kHlcMax + (1ull << 32);
constexpr int64_t kPullMs = 3000, kStepMs = 50;
constexpr int kHeadTries = 3, kTries = 4;
constexpr char kOwedMagic[6] = {'F', 'D', 'C', 'L', 'O', '2'}, kOwedOld[6] = {'F', 'D', 'C', 'L', 'O', '1'};
constexpr size_t kOwedMax = 65536, kOwedRow = 25, kOwedOldHead = 15, kOwedHead = 23;
constexpr int64_t kNoTime = -1;
constexpr uint8_t kOwedOver = 1, kOwedPending = 2;

constexpr uint16_t bit(LogKind k) { return (uint16_t)(1u << (uint8_t)k); }

constexpr uint16_t kUnitKinds = bit(LogKind::Preset) | bit(LogKind::EqFile) | bit(LogKind::Setting) |
                                bit(LogKind::History);
constexpr uint16_t kCardKinds = (uint16_t)(((1u << kLogKinds) - 1) & ~(unsigned)kUnitKinds);
constexpr uint16_t kStoreKinds = bit(LogKind::Lyric) | bit(LogKind::Artist) | bit(LogKind::Source) |
                                 bit(LogKind::ArtBlock) | bit(LogKind::Cover);
constexpr uint16_t kKnowsCovers = 1u << 15;
static_assert(kLogKinds == 15, "the head's seed marks have no bit left for another kind");
constexpr uint16_t kAreaKinds = (uint16_t)(kCardKinds & ~(bit(LogKind::Artist) | bit(LogKind::Source) |
                                                           bit(LogKind::ArtBlock)));
constexpr uint16_t kPathKinds = bit(LogKind::File) | bit(LogKind::Playlist) | bit(LogKind::PlRow) |
                                bit(LogKind::Preset) | bit(LogKind::EqFile);

constexpr uint16_t kWalkKinds = bit(LogKind::File) | bit(LogKind::Playlist) | bit(LogKind::PlRow);

const std::atomic<bool> kNever{false};

enum class Got : uint8_t { None, Ok, Bad, Newer, Unread, Stop };

using KindKey = std::pair<uint8_t, uint64_t>;
using Rows = std::vector<std::pair<uint64_t, uint32_t>>;

template <class T> void put_le(std::vector<uint8_t>& out, const T& v)
{
    const uint8_t* p = (const uint8_t*)&v;
    out.insert(out.end(), p, p + sizeof v);
}

template <class T> T take(const uint8_t* p)
{
    T v;
    memcpy(&v, p, sizeof v);
    return v;
}

void put_str(std::vector<uint8_t>& out, const std::string& s)
{
    put_le(out, (uint16_t)s.size());
    out.insert(out.end(), s.begin(), s.end());
}

bool has_kind(uint16_t set, uint8_t kind) { return kind < kLogKinds && (set >> kind & 1); }

bool card_rel_ok(std::string_view rel)
{
    if (rel.find('\0') != std::string_view::npos)
        return false;
    for (size_t a = 0; a <= rel.size();) {
        size_t b = rel.find('/', a);
        if (b == std::string_view::npos)
            b = rel.size();
        std::string_view part = rel.substr(a, b - a);
        if (part.empty() || part == "." || part == "..")
            return false;
        a = b + 1;
    }
    return true;
}

bool above(uint64_t hlc, uint64_t origin, uint64_t hlc2, uint64_t origin2)
{
    return hlc != hlc2 ? hlc > hlc2 : origin > origin2;
}

bool stamp_ok(uint64_t hlc) { return (hlc >> 16) <= kHlcMaxMs; }

bool pread_all(int fd, void* p, size_t n, uint64_t off)
{
    size_t got = 0;
    while (got < n) {
        ssize_t r = pread(fd, (uint8_t*)p + got, n - got, (off_t)(off + got));
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0) {
            if (r == 0)
                errno = EIO;
            return false;
        }
        got += (size_t)r;
    }
    return true;
}

bool write_all(int fd, const uint8_t* p, size_t n)
{
    while (n) {
        ssize_t w = ::write(fd, p, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0) {
            if (w == 0)
                errno = EIO;
            return false;
        }
        p += w;
        n -= (size_t)w;
    }
    return true;
}

struct Fd {
    int fd;

    explicit Fd(int f) : fd(f) {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() { ::close(fd); }
};

using FdRef = std::shared_ptr<Fd>;

FdRef fd_open(const std::string& path, int flags)
{
    int f = ::open(path.c_str(), flags | O_CLOEXEC);
    return f < 0 ? nullptr : std::make_shared<Fd>(f);
}

struct Rec {
    uint64_t pos = 0, key = 0, hlc = 0, origin = 0;
    uint32_t len = 0;
    uint8_t here = 0, kind = 0, flags = 0;
    size_t size() const { return kRecHead + len + 4; }
};

bool rec_parse(const uint8_t* p, size_t n, Rec& r)
{
    if (n < kRecHead)
        return false;
    r.pos = take<uint64_t>(p);
    r.here = p[8];
    r.len = take<uint32_t>(p + 9);
    if (r.here > 1 || r.len < kFixed || r.len > kLogEntryMax || n < r.size() || !p[13] ||
        take<uint32_t>(p + kRecHead + r.len) != crc32(p, kRecHead + r.len))
        return false;
    r.kind = p[14];
    r.flags = p[15];
    r.hlc = take<uint64_t>(p + 17);
    r.origin = take<uint64_t>(p + 25);
    r.key = take<uint64_t>(p + 33);
    return stamp_ok(r.hlc) && r.pos <= kPosMax;
}

std::vector<uint8_t> rec_bytes(uint64_t pos, uint8_t here, const uint8_t* e, size_t n)
{
    std::vector<uint8_t> b;
    b.reserve(n + kRecHead);
    put_le(b, pos);
    b.push_back(here);
    b.insert(b.end(), e, e + n);
    put_le(b, crc32(b.data(), b.size()));
    return b;
}

KindKey key_of(const std::vector<uint8_t>& r) { return {r[14], take<uint64_t>(r.data() + 33)}; }

struct TailRow {
    uint64_t pos = 0, key = 0;
    uint32_t at = 0, len = 0;
    uint8_t kind = 0, here = 0, flags = 0;
    bool more = false;
    std::vector<uint8_t> raw;
};

struct TailFds {
    FdRef tail, more;

    explicit operator bool() const { return tail != nullptr; }
    void reset()
    {
        tail.reset();
        more.reset();
    }
};

TailRow tail_row(const Rec& x, uint32_t at)
{
    TailRow r;
    r.pos = x.pos;
    r.key = x.key;
    r.at = at;
    r.len = (uint32_t)x.size();
    r.kind = x.kind;
    r.here = x.here;
    r.flags = x.flags;
    return r;
}

bool tail_bytes(const TailRow& r, const TailFds& fds, std::vector<uint8_t>& out)
{
    const FdRef& fd = r.more ? fds.more : fds.tail;
    if (!r.raw.empty()) {
        out = r.raw;
        return true;
    }
    Rec x;
    out.resize(r.len);
    return fd && pread_all(fd->fd, out.data(), out.size(), r.at) && rec_parse(out.data(), out.size(), x) &&
           x.size() == r.len && x.pos == r.pos && x.key == r.key && x.kind == r.kind;
}

void rec_out(const uint8_t* p, size_t n, LogRec& out)
{
    out = LogRec{};
    out.pos = take<uint64_t>(p);
    out.here = p[8] != 0;
    out.kind = (LogKind)p[14];
    out.hlc = take<uint64_t>(p + 17);
    out.origin = take<uint64_t>(p + 25);
    out.key = take<uint64_t>(p + 33);
    out.entry.assign(p + 9, p + n - 4);
}

struct Tomb {
    uint64_t pos = 0, key = 0, hlc = 0, origin = 0;
    uint8_t kind = 0;
};

std::vector<uint8_t> tomb_bytes(const Tomb& t)
{
    std::vector<uint8_t> b;
    put_le(b, t.pos);
    b.push_back(t.kind);
    put_le(b, t.key);
    put_le(b, t.hlc);
    put_le(b, t.origin);
    put_le(b, crc32(b.data(), b.size()));
    return b;
}

bool tomb_parse(const uint8_t* p, Tomb& t)
{
    if (take<uint32_t>(p + 33) != crc32(p, 33))
        return false;
    t.pos = take<uint64_t>(p);
    t.kind = p[8];
    t.key = take<uint64_t>(p + 9);
    t.hlc = take<uint64_t>(p + 17);
    t.origin = take<uint64_t>(p + 25);
    return stamp_ok(t.hlc) && t.pos <= kPosMax;
}

void tomb_out(const Tomb& t, LogRec& out)
{
    out = LogRec{};
    out.pos = t.pos;
    out.kind = (LogKind)t.kind;
    out.key = t.key;
    out.hlc = t.hlc;
    out.origin = t.origin;
    out.here = true;
    out.tomb = true;
}

class Window {
public:
    Window(int fd, uint64_t end) : fd_(fd), end_(end) {}

    const uint8_t* at(uint64_t off, size_t n)
    {
        if (off >= base_ && off + n <= base_ + buf_.size())
            return buf_.data() + (off - base_);
        if (off + n > end_)
            return nullptr;
        size_t want = (size_t)std::min<uint64_t>(std::max(n, kWindow), end_ - off);
        buf_.resize(want);
        if (!pread_all(fd_, buf_.data(), want, off)) {
            buf_.clear();
            return nullptr;
        }
        base_ = off;
        return buf_.data();
    }

private:
    int fd_;
    uint64_t end_, base_ = 0;
    std::vector<uint8_t> buf_;
};

class Out {
public:
    Out() = default;
    Out(const Out&) = delete;
    Out& operator=(const Out&) = delete;

    ~Out()
    {
        if (fd_ >= 0)
            ::close(fd_);
    }

    bool open(const std::string& path, mode_t mode)
    {
        path_ = path;
        tmp_ = path + ".tmp";
        ::unlink(tmp_.c_str());
        fd_ = ::open(tmp_.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, mode);
        ok_ = fd_ >= 0;
        return ok_;
    }

    bool again()
    {
        if (fd_ >= 0 || !ok_)
            return ok_;
        struct stat st;
        errno = 0;
        fd_ = ::open(tmp_.c_str(), O_WRONLY | O_NOFOLLOW | O_CLOEXEC);
        ok_ = fd_ >= 0 && fstat(fd_, &st) == 0 && S_ISREG(st.st_mode) && (uint64_t)st.st_size == at_ &&
              lseek(fd_, 0, SEEK_END) == (off_t)at_;
        return ok_;
    }

    bool rest()
    {
        drain();
        if (fd_ >= 0) {
            ::sync_file_range(fd_, 0, 0, SYNC_FILE_RANGE_WRITE);
            ok_ = ::close(fd_) == 0 && ok_;
            fd_ = -1;
        }
        return ok_;
    }

    void shut()
    {
        if (fd_ >= 0)
            ::close(fd_);
        fd_ = -1;
        ok_ = false;
    }

    const std::string& tmp() const { return tmp_; }

    void put(const void* p, size_t n)
    {
        const uint8_t* b = (const uint8_t*)p;
        buf_.insert(buf_.end(), b, b + n);
        if (buf_.size() >= kWindow)
            drain();
    }

    bool patch(uint64_t off, const void* p, size_t n)
    {
        drain();
        const uint8_t* b = (const uint8_t*)p;
        size_t at = 0;
        while (ok_ && at < n) {
            ssize_t w = pwrite(fd_, b + at, n - at, (off_t)(off + at));
            if (w < 0 && errno == EINTR)
                continue;
            if (w <= 0)
                ok_ = false;
            else
                at += (size_t)w;
        }
        return ok_;
    }

    bool done()
    {
        drain();
        if (fd_ < 0)
            return false;
        bool ok = ok_ && fsync(fd_) == 0;
        ok = ::close(fd_) == 0 && ok;
        fd_ = -1;
        if (!ok || rename_sync(tmp_.c_str(), path_.c_str()) != 0) {
            ::unlink(tmp_.c_str());
            return false;
        }
        return fsync_dir(dir_of(path_));
    }

private:
    void drain()
    {
        if (ok_ && !buf_.empty()) {
            ok_ = write_all(fd_, buf_.data(), buf_.size());
            at_ += buf_.size();
        }
        buf_.clear();
    }

    std::string path_, tmp_;
    std::vector<uint8_t> buf_;
    uint64_t at_ = 0;
    int fd_ = -1;
    bool ok_ = false;
};

struct Base {
    uint64_t epoch = 0, pos = 0, tombs_at = kBaseHead, size = kBaseHead;
    uint32_t ntomb = 0;
    std::vector<uint32_t> offs;
    Rows rows;

    size_t count() const { return offs.size() + ntomb; }
};

struct Head {
    uint64_t card = 0, epoch = 0, pos = 0, floor = 0, hwm = 0, inherit_pos = 0, rfrom = 0, rto = 0, rlow = 0;
    uint16_t seeds = 0, inherit = 0;
    std::vector<std::pair<uint64_t, uint64_t>> drops;
};

struct Log {
    Head h;
    std::shared_ptr<Base> base;
    FdRef bfd, ifd;
    TailFds tfd;
    std::vector<TailRow> tail;
    std::map<KindKey, size_t> at;
    size_t written = 0, bytes = 0;
    uint64_t dpos = 0, vpos = 0, vhwm = 0, tsize = 0, msize = 0;
    size_t capped_n = 0;
    bool capped = false, redone = false, owes_more = false;
};

struct Pend {
    uint64_t card = 0, epoch = 0, pos = 0, hwm = 0;
    std::vector<std::vector<uint8_t>> recs;
    std::vector<uint8_t> here_only;
    size_t bytes = 0;
    bool dirty = false;
};

struct Seen {
    uint64_t card = 0, epoch = 0, pos = 0, hwm = 0, rpos = 0;
};

struct Item {
    const uint8_t* p = nullptr;
    size_t n = 0;
    uint64_t pos = 0, key = 0, hlc = 0, origin = 0;
    uint8_t kind = 0, flags = 0, here = 0;
    bool tomb = false;
};

Item item_of(const uint8_t* p, const Rec& r)
{
    Item i;
    i.p = p;
    i.n = r.size();
    i.pos = r.pos;
    i.key = r.key;
    i.hlc = r.hlc;
    i.origin = r.origin;
    i.kind = r.kind;
    i.flags = r.flags;
    i.here = r.here;
    return i;
}

void retail(Log& lg)
{
    lg.at.clear();
    lg.bytes = 0;
    for (size_t i = 0; i < lg.tail.size(); i++) {
        lg.at[{lg.tail[i].kind, lg.tail[i].key}] = i;
        lg.bytes += lg.tail[i].len;
    }
}

void log_append(Log& lg, uint64_t hi, const uint8_t* e, size_t n, uint8_t on)
{
    uint64_t pos = std::max(hi + 1, lg.h.pos + 1);
    TailRow r;
    r.raw = rec_bytes(pos, on, e, n);
    r.pos = pos;
    r.key = take<uint64_t>(e + 24);
    r.len = (uint32_t)r.raw.size();
    r.kind = e[5];
    r.here = on;
    r.flags = e[6];
    lg.tail.push_back(std::move(r));
    lg.at[{e[5], take<uint64_t>(e + 24)}] = lg.tail.size() - 1;
    lg.bytes += lg.tail.back().len;
    lg.h.pos = pos;
    lg.h.hwm = std::max(lg.h.hwm, take<uint64_t>(e + 8));
}

int base_find(const Base& b, int fd, uint8_t kind, uint64_t key, LogRec& out)
{
    KindKey want{kind, key};
    size_t lo = 0, hi = b.offs.size();
    uint8_t h[41];
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (!pread_all(fd, h, sizeof h, b.offs[mid]))
            return -1;
        KindKey k{h[14], take<uint64_t>(h + 33)};
        if (k == want) {
            uint32_t len = take<uint32_t>(h + 9);
            if (len < kFixed || len > kLogEntryMax)
                return -1;
            std::vector<uint8_t> r(kRecHead + len + 4);
            Rec x;
            if (!pread_all(fd, r.data(), r.size(), b.offs[mid]) || !rec_parse(r.data(), r.size(), x))
                return -1;
            rec_out(r.data(), r.size(), out);
            return 1;
        }
        if (k < want)
            lo = mid + 1;
        else
            hi = mid;
    }
    lo = 0;
    hi = b.ntomb;
    uint8_t t[kTomb];
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        Tomb x;
        if (!pread_all(fd, t, kTomb, b.tombs_at + (uint64_t)mid * kTomb) || !tomb_parse(t, x))
            return -1;
        KindKey k{x.kind, x.key};
        if (k == want) {
            tomb_out(x, out);
            return 1;
        }
        if (k < want)
            lo = mid + 1;
        else
            hi = mid;
    }
    return 0;
}

struct Walk {
    size_t ri = 0, ti = 0;
    std::map<KindKey, size_t>::const_iterator it;
};

template <class F>
ChgDone walk(Walk& at, const Base& b, int fd, const std::vector<TailRow>& tail, const TailFds& tfd,
             const std::map<KindKey, size_t>& last, const std::atomic<bool>& stop, int64_t until, F&& fn)
{
    Window rw(fd, b.tombs_at), tw(fd, b.size);
    size_t &ri = at.ri, &ti = at.ti, steps = 0;
    auto& it = at.it;
    Item r, t;
    std::vector<uint8_t> rec;
    bool hr = false, ht = false;
    for (;;) {
        if (!(++steps & 63)) {
            if (stop.load())
                return ChgDone::Stop;
            if (clock_ms(CLOCK_MONOTONIC) >= until)
                return ChgDone::More;
        }
        if (!hr && ri < b.offs.size()) {
            const uint8_t* p = rw.at(b.offs[ri], kRecHead);
            if (!p)
                return ChgDone::Fail;
            size_t n = kRecHead + take<uint32_t>(p + 9) + 4;
            Rec x;
            if (n > kRecHead + kLogEntryMax + 4 || !(p = rw.at(b.offs[ri], n)) || !rec_parse(p, n, x))
                return ChgDone::Fail;
            r = item_of(p, x);
            hr = true;
        }
        if (!ht && ti < b.ntomb) {
            const uint8_t* p = tw.at(b.tombs_at + (uint64_t)ti * kTomb, kTomb);
            Tomb x;
            if (!p || !tomb_parse(p, x))
                return ChgDone::Fail;
            t = Item{};
            t.p = p;
            t.n = kTomb;
            t.pos = x.pos;
            t.key = x.key;
            t.hlc = x.hlc;
            t.origin = x.origin;
            t.kind = x.kind;
            t.here = 1;
            t.tomb = true;
            ht = true;
        }
        bool hl = it != last.end();
        if (!hr && !ht && !hl)
            return ChgDone::Ok;
        KindKey best{};
        bool any = false;
        auto pick = [&](bool has, const KindKey& k) {
            if (has && (!any || k < best)) {
                best = k;
                any = true;
            }
        };
        pick(hr, {r.kind, r.key});
        pick(ht, {t.kind, t.key});
        pick(hl, hl ? it->first : KindKey{});
        if (hl && it->first == best) {
            Rec x;
            if (!tail_bytes(tail[it->second], tfd, rec) || !rec_parse(rec.data(), rec.size(), x))
                return ChgDone::Fail;
            fn(item_of(rec.data(), x));
            ++it;
        } else if (hr && KindKey{r.kind, r.key} == best) {
            fn(r);
        } else {
            fn(t);
        }
        if (hr && KindKey{r.kind, r.key} == best) {
            hr = false;
            ri++;
        }
        if (ht && KindKey{t.kind, t.key} == best) {
            ht = false;
            ti++;
        }
    }
}

std::vector<uint8_t> head_bytes(const Head& h)
{
    std::vector<uint8_t> b(kHeadMagic, kHeadMagic + 6);
    b.push_back(1);
    put_le(b, h.card);
    put_le(b, h.epoch);
    put_le(b, h.pos);
    put_le(b, h.floor);
    put_le(b, h.hwm);
    put_le(b, h.seeds);
    put_le(b, h.inherit);
    put_le(b, h.inherit_pos);
    put_le(b, h.rfrom);
    put_le(b, h.rto);
    put_le(b, h.rlow);
    b.push_back((uint8_t)h.drops.size());
    for (const auto& d : h.drops) {
        put_le(b, d.first);
        put_le(b, d.second);
    }
    put_le(b, crc32(b.data(), b.size()));
    return b;
}

Got head_read(const std::string& path, Head& h, int& err)
{
    std::vector<uint8_t> b;
    errno = 0;
    if (!read_file(path, b, 4096)) {
        err = errno;
        if (err == ENOENT || err == ENOTDIR)
            return Got::None;
        return err ? Got::Unread : Got::Bad;
    }
    const uint8_t* p = b.data();
    if (b.size() < 7 || memcmp(p, kHeadMagic, 6) != 0)
        return Got::Bad;
    if (p[6] > 1)
        return Got::Newer;
    if (p[6] != 1 || b.size() < kHeadBytes + 4 || b.size() != kHeadBytes + 16 * (size_t)p[83] + 4 ||
        take<uint32_t>(p + b.size() - 4) != crc32(p, b.size() - 4))
        return Got::Bad;
    h.card = take<uint64_t>(p + 7);
    h.epoch = take<uint64_t>(p + 15);
    h.pos = take<uint64_t>(p + 23);
    h.floor = take<uint64_t>(p + 31);
    h.hwm = take<uint64_t>(p + 39);
    h.seeds = take<uint16_t>(p + 47);
    h.inherit = take<uint16_t>(p + 49);
    h.inherit_pos = take<uint64_t>(p + 51);
    h.rfrom = take<uint64_t>(p + 59);
    h.rto = take<uint64_t>(p + 67);
    h.rlow = take<uint64_t>(p + 75);
    h.drops.clear();
    for (size_t i = 0, nd = p[83]; i < nd; i++)
        h.drops.emplace_back(take<uint64_t>(p + kHeadBytes + 16 * i), take<uint64_t>(p + kHeadBytes + 16 * i + 8));
    return stamp_ok(h.hwm) && h.pos <= kPosMax && h.floor <= kPosMax && h.inherit_pos <= kPosMax ? Got::Ok : Got::Bad;
}

Got base_read(const std::string& path, Log& lg, uint64_t me, uint64_t& own, int& err, const std::atomic<bool>& stop)
{
    FdRef fd = fd_open(path, O_RDONLY);
    if (!fd) {
        err = errno;
        return err == ENOENT || err == ENOTDIR ? Got::None : Got::Unread;
    }
    struct stat st;
    if (fstat(fd->fd, &st) != 0) {
        err = errno;
        return Got::Unread;
    }
    if (st.st_size < 0 || (uint64_t)st.st_size > kBaseMax)
        return Got::Bad;
    auto b = std::make_shared<Base>();
    b->size = (uint64_t)st.st_size;
    Window w(fd->fd, b->size);
    auto at = [&](uint64_t off, size_t n, const uint8_t*& p) {
        if (off + n > b->size)
            return Got::Bad;
        p = w.at(off, n);
        err = errno;
        return p ? Got::Ok : Got::Unread;
    };
    const uint8_t* p = nullptr;
    Got g = at(0, kBaseHead, p);
    if (g != Got::Ok)
        return g;
    if (memcmp(p, kBaseMagic, 6) != 0)
        return Got::Bad;
    b->epoch = take<uint64_t>(p + 6);
    b->pos = take<uint64_t>(p + 14);
    uint32_t nrec = take<uint32_t>(p + 22);
    b->ntomb = take<uint32_t>(p + 26);
    if (b->pos > kPosMax || nrec > kRecMax || b->ntomb > kLogTombsMax ||
        kBaseHead + (uint64_t)nrec * (kRecHead + kFixed + 4) + (uint64_t)b->ntomb * kTomb > b->size)
        return Got::Bad;
    uint64_t off = kBaseHead;
    KindKey prev{};
    for (uint32_t i = 0; i < nrec; i++) {
        if (!(i & 255) && stop.load())
            return Got::Stop;
        if ((g = at(off, kRecHead, p)) != Got::Ok)
            return g;
        size_t n = kRecHead + take<uint32_t>(p + 9) + 4;
        Rec r;
        if (n > kRecHead + kLogEntryMax + 4)
            return Got::Bad;
        if ((g = at(off, n, p)) != Got::Ok)
            return g;
        if (!rec_parse(p, n, r) || r.pos > b->pos || (i && !(prev < KindKey{r.kind, r.key})))
            return Got::Bad;
        prev = {r.kind, r.key};
        b->offs.push_back((uint32_t)off);
        lg.h.hwm = std::max(lg.h.hwm, r.hlc);
        if (me && r.origin == me)
            own = std::max(own, r.hlc);
        off += n;
    }
    b->tombs_at = off;
    if (off + (uint64_t)b->ntomb * kTomb != b->size)
        return Got::Bad;
    for (uint32_t i = 0; i < b->ntomb; i++) {
        Tomb x;
        if (!(i & 255) && stop.load())
            return Got::Stop;
        if ((g = at(off, kTomb, p)) != Got::Ok)
            return g;
        if (!tomb_parse(p, x) || x.pos > b->pos || (i && !(prev < KindKey{x.kind, x.key})))
            return Got::Bad;
        prev = {x.kind, x.key};
        lg.h.hwm = std::max(lg.h.hwm, x.hlc);
        if (me && x.origin == me)
            own = std::max(own, x.hlc);
        off += kTomb;
    }
    lg.h.pos = std::max(lg.h.pos, b->pos);
    lg.base = b;
    lg.bfd = fd;
    return Got::Ok;
}

bool row_ok(const Base& b, uint64_t off)
{
    if (off >= b.tombs_at)
        return (off - b.tombs_at) % kTomb == 0 && (off - b.tombs_at) / kTomb < b.ntomb;
    return std::binary_search(b.offs.begin(), b.offs.end(), (uint32_t)off);
}

bool idx_put(const std::string& path, Rows& rows, uint64_t epoch, uint64_t pos, mode_t mode)
{
    std::sort(rows.begin(), rows.end());
    std::vector<uint8_t> b;
    b.reserve(kIdxHead + rows.size() * kIdxRow + 4);
    put_le(b, epoch);
    put_le(b, pos);
    put_le(b, (uint32_t)rows.size());
    for (const auto& r : rows) {
        put_le(b, r.first);
        put_le(b, r.second);
    }
    put_le(b, crc32(b.data(), b.size()));
    return write_atomic(path, b.data(), b.size(), "", mode);
}

bool idx_ok(const std::string& path, const Base& b, int bfd, FdRef& out)
{
    FdRef fd = fd_open(path, O_RDONLY);
    if (!fd)
        return false;
    uint64_t rows = b.count(), size = kIdxHead + rows * kIdxRow + 4;
    struct stat st;
    uint8_t h[kIdxHead];
    if (fstat(fd->fd, &st) != 0 || (uint64_t)st.st_size != size || !pread_all(fd->fd, h, kIdxHead, 0) ||
        take<uint64_t>(h) != b.epoch || take<uint64_t>(h + 8) != b.pos || take<uint32_t>(h + 16) != rows)
        return false;
    uint32_t crc = crc32(h, kIdxHead);
    uint64_t prev = 0;
    std::vector<std::pair<uint32_t, uint64_t>> by_off;
    if (bfd >= 0)
        by_off.reserve(b.count());
    Window w(fd->fd, size);
    for (uint64_t i = 0; i < rows; i++) {
        const uint8_t* p = w.at(kIdxHead + i * kIdxRow, kIdxRow);
        if (!p)
            return false;
        uint64_t pos = take<uint64_t>(p);
        uint32_t off = take<uint32_t>(p + 8);
        if ((i && pos <= prev) || pos > b.pos || !row_ok(b, off))
            return false;
        prev = pos;
        if (bfd >= 0)
            by_off.emplace_back(off, pos);
        crc = crc32(p, kIdxRow, crc);
    }
    uint8_t tail[4];
    if (!pread_all(fd->fd, tail, 4, size - 4) || take<uint32_t>(tail) != crc)
        return false;
    std::sort(by_off.begin(), by_off.end());
    Window bw(bfd, b.size);
    for (size_t i = 0; i < by_off.size(); i++) {
        const uint8_t* p = bw.at(by_off[i].first, 8);
        if ((i && by_off[i].first == by_off[i - 1].first) || !p || take<uint64_t>(p) != by_off[i].second)
            return false;
    }
    out = fd;
    return true;
}

bool idx_rows(const Base& b, int fd, Rows& rows)
{
    rows.clear();
    Window w(fd, b.size);
    for (uint32_t o : b.offs) {
        const uint8_t* p = w.at(o, 8);
        if (!p)
            return false;
        rows.emplace_back(take<uint64_t>(p), o);
    }
    for (uint32_t i = 0; i < b.ntomb; i++) {
        uint64_t o = b.tombs_at + (uint64_t)i * kTomb;
        const uint8_t* p = w.at(o, 8);
        if (!p)
            return false;
        rows.emplace_back(take<uint64_t>(p), (uint32_t)o);
    }
    std::sort(rows.begin(), rows.end());
    return true;
}

bool idx_make(const std::string& path, const Base& b, int bfd, mode_t mode, FdRef& out)
{
    Rows rows;
    if (!idx_rows(b, bfd, rows) || !idx_put(path, rows, b.epoch, b.pos, mode))
        return false;
    log_event("funeos: chglog: %s written again from its base\n", path.c_str());
    return idx_ok(path, b, bfd, out);
}

bool base_same(const std::string& path, const Base& b, FdRef& out)
{
    FdRef fd = fd_open(path, O_RDONLY);
    struct stat st;
    uint8_t h[kBaseHead];
    if (!fd || fstat(fd->fd, &st) != 0 || (uint64_t)st.st_size != b.size || !pread_all(fd->fd, h, kBaseHead, 0) ||
        memcmp(h, kBaseMagic, 6) != 0 || take<uint64_t>(h + 6) != b.epoch || take<uint64_t>(h + 14) != b.pos ||
        take<uint32_t>(h + 22) != b.offs.size() || take<uint32_t>(h + 26) != b.ntomb)
        return false;
    out = fd;
    return true;
}

bool tail_same(const std::string& path, const Head& h, uint64_t size, bool ro, FdRef& out)
{
    FdRef fd = fd_open(path, ro ? O_RDONLY : O_RDWR | O_APPEND);
    struct stat st;
    uint8_t b[kFileHead];
    if (!fd || fstat(fd->fd, &st) != 0 || (uint64_t)st.st_size != size || !pread_all(fd->fd, b, kFileHead, 0) ||
        memcmp(b, kTailMagic, 6) != 0 || take<uint64_t>(b + 6) != h.card || take<uint64_t>(b + 14) != h.epoch)
        return false;
    out = fd;
    return true;
}

struct More {
    uint64_t card = 0, epoch = 0, join = 0, tsize = 0, size = 0, own = 0, hwm = 0;
    std::vector<TailRow> rows;
    FdRef fd;
};

bool more_same(const std::string& path, const Head& h, uint64_t size, bool ro, FdRef& out)
{
    if (!size)
        return true;
    FdRef fd = fd_open(path, ro ? O_RDONLY : O_RDWR | O_APPEND);
    struct stat st;
    uint8_t b[kMoreHead];
    if (!fd || fstat(fd->fd, &st) != 0 || (uint64_t)st.st_size != size || !pread_all(fd->fd, b, kMoreHead, 0) ||
        memcmp(b, kMoreMagic, 6) != 0 || take<uint64_t>(b + 6) != h.card || take<uint64_t>(b + 14) != h.epoch)
        return false;
    out = fd;
    return true;
}

bool tail_open(const std::string& path, Log& lg)
{
    lg.tfd.tail = fd_open(path, O_RDWR | O_APPEND);
    return lg.tfd.tail != nullptr;
}

std::vector<uint8_t> more_head(const Head& h, uint64_t join, uint64_t tsize)
{
    std::vector<uint8_t> b(kMoreMagic, kMoreMagic + 6);
    put_le(b, h.card);
    put_le(b, h.epoch);
    put_le(b, join);
    put_le(b, tsize);
    put_le(b, crc32(b.data(), b.size()));
    return b;
}

bool rows_write(const std::string& path, const std::vector<uint8_t>& head, const std::vector<TailRow>& rows,
                size_t& i, uint64_t most, const TailFds& from, mode_t mode, std::vector<uint32_t>& at, uint64_t& size)
{
    std::vector<uint8_t> b;
    Out out;
    if (!out.open(path, mode))
        return false;
    out.put(head.data(), head.size());
    size = head.size();
    for (; i < rows.size() && size + rows[i].len <= most; i++) {
        if (!tail_bytes(rows[i], from, b)) {
            int e = errno;
            out.shut();
            ::unlink(out.tmp().c_str());
            errno = e;
            return false;
        }
        at.push_back((uint32_t)size);
        out.put(b.data(), b.size());
        size += b.size();
    }
    return out.done();
}

bool more_gone(const std::string& path)
{
    if (::unlink(path.c_str()) == 0)
        fsync_dir(dir_of(path));
    else if (errno != ENOENT)
        return false;
    return true;
}

bool tail_write(const std::string& files, const Head& h, uint64_t base_pos, const std::vector<TailRow>& rows,
                const TailFds& from, mode_t mode, std::vector<uint32_t>& at, size_t& split, uint64_t& size,
                uint64_t& msize, bool keep = false)
{
    std::vector<uint8_t> b(kTailMagic, kTailMagic + 6);
    put_le(b, h.card);
    put_le(b, h.epoch);
    size_t i = 0;
    at.clear();
    msize = 0;
    if (!rows_write(files + "tail", b, rows, i, kTailKept, from, mode, at, size))
        return false;
    split = i;
    if (i == rows.size())
        return keep || more_gone(files + "more");
    return rows_write(files + "more", more_head(h, i ? rows[i - 1].pos : base_pos, size), rows, i, UINT64_MAX, from,
                      mode, at, msize);
}

void tail_took(Log& lg, const std::vector<uint32_t>& at, size_t first, size_t split)
{
    for (size_t i = 0; i < at.size(); i++) {
        TailRow& r = lg.tail[first + i];
        r.at = at[i];
        r.more = i >= split;
        std::vector<uint8_t>().swap(r.raw);
    }
}

bool tail_put(const std::string& files, Log& lg, mode_t mode, bool keep = false)
{
    std::vector<uint32_t> at;
    uint64_t size = 0, msize = 0;
    size_t split = 0;
    if (!tail_write(files, lg.h, lg.base ? lg.base->pos : 0, lg.tail, lg.tfd, mode, at, split, size, msize,
                    keep))
        return false;
    tail_took(lg, at, 0, split);
    lg.written = lg.tail.size();
    lg.tsize = size;
    lg.msize = msize;
    lg.tfd.reset();
    if (msize && !(lg.tfd.more = fd_open(files + "more", O_RDWR | O_APPEND)))
        return false;
    return tail_open(files + "tail", lg);
}

template <class F> bool rows_read(Window& w, uint64_t size, uint64_t& off, uint64_t last, F&& fn)
{
    const uint8_t* p;
    while (off + kRecHead <= size) {
        if (!(p = w.at(off, kRecHead)))
            return false;
        size_t n = kRecHead + (size_t)take<uint32_t>(p + 9) + 4;
        if (n > kRecHead + kLogEntryMax + 4 || off + n > size)
            break;
        if (!(p = w.at(off, n)))
            return false;
        Rec r;
        if (!rec_parse(p, n, r) || r.pos <= last)
            break;
        last = r.pos;
        fn(r, off);
        off += n;
    }
    return true;
}

bool more_new(const std::string& files, Log& lg, mode_t mode)
{
    if (lg.written == lg.tail.size())
        return more_gone(files + "more");
    std::vector<uint32_t> at;
    std::vector<TailRow> rows(lg.tail.begin() + (ptrdiff_t)lg.written, lg.tail.end());
    size_t i = 0;
    uint64_t join = lg.written ? lg.tail[lg.written - 1].pos : lg.base ? lg.base->pos : 0;
    uint64_t size = 0;
    if (!rows_write(files + "more", more_head(lg.h, join, lg.tsize), rows, i, UINT64_MAX, lg.tfd, mode, at, size))
        return false;
    lg.msize = size;
    tail_took(lg, at, lg.written, 0);
    lg.written = lg.tail.size();
    return (lg.tfd.more = fd_open(files + "more", O_RDWR | O_APPEND)) != nullptr;
}

bool deep_put(const std::string& files, Log& lg, mode_t mode)
{
    size_t split = 0;
    uint64_t size = kFileHead, msize = 0;
    auto here = [&](const TailRow& r) { return !r.more && r.raw.empty() && size + r.len <= kTailKept; };
    while (split < lg.tail.size() && here(lg.tail[split]))
        size += lg.tail[split++].len;
    if (split == lg.tail.size())
        return tail_put(files, lg, mode);
    std::vector<uint32_t> at, over;
    std::vector<uint8_t> b(kTailMagic, kTailMagic + 6), hb = head_bytes(lg.h);
    put_le(b, lg.h.card);
    put_le(b, lg.h.epoch);
    uint64_t join = split ? lg.tail[split - 1].pos : lg.base ? lg.base->pos : 0;
    size_t i = split, k = 0;
    if (!rows_write(files + "more", more_head(lg.h, join, size), lg.tail, i, UINT64_MAX, lg.tfd, mode, over, msize) ||
        !write_atomic(files + "head", hb.data(), hb.size(), "", mode) ||
        !rows_write(files + "tail", b, lg.tail, k, size, lg.tfd, mode, at, size))
        return false;
    at.insert(at.end(), over.begin(), over.end());
    tail_took(lg, at, 0, split);
    lg.written = lg.tail.size();
    lg.tsize = size;
    lg.msize = msize;
    lg.tfd.reset();
    return (lg.tfd.more = fd_open(files + "more", O_RDWR | O_APPEND)) && tail_open(files + "tail", lg);
}

Got tail_read(const std::string& path, Log& lg, bool rw, uint64_t me, uint64_t& own, bool& rewrite, bool& torn, int& err)
{
    rewrite = true;
    FdRef fd = fd_open(path, O_RDONLY);
    if (!fd) {
        err = errno;
        return err == ENOENT || err == ENOTDIR ? Got::None : Got::Unread;
    }
    struct stat st;
    if (fstat(fd->fd, &st) != 0) {
        err = errno;
        return Got::Unread;
    }
    uint64_t size = st.st_size < 0 ? 0 : (uint64_t)st.st_size;
    if (size < kFileHead || size > kTailFile)
        return Got::Bad;
    Window w(fd->fd, size);
    const uint8_t* p = w.at(0, kFileHead);
    if (!p) {
        err = errno;
        return Got::Unread;
    }
    if (memcmp(p, kTailMagic, 6) != 0)
        return Got::Bad;
    rewrite = take<uint64_t>(p + 6) != lg.h.card || take<uint64_t>(p + 14) != lg.h.epoch;
    uint64_t below = lg.base ? lg.base->pos : 0, off = kFileHead;
    if (!rows_read(w, size, off, 0, [&](const Rec& r, uint64_t at) {
            if (r.pos <= below) {
                rewrite = true;
                return;
            }
            lg.tail.push_back(tail_row(r, (uint32_t)at));
            lg.h.pos = std::max(lg.h.pos, r.pos);
            lg.h.hwm = std::max(lg.h.hwm, r.hlc);
            if (me && r.origin == me)
                own = std::max(own, r.hlc);
        })) {
        err = errno;
        return Got::Unread;
    }
    rewrite = rewrite || size > kTailOld;
    lg.tsize = size;
    torn = off < size;
    if (torn) {
        fprintf(stderr, "funeos: chglog: %s torn at %llu of %llu bytes, cut there\n", path.c_str(),
                (unsigned long long)off, (unsigned long long)size);
        if (rw && !rewrite) {
            FdRef out = fd_open(path, O_WRONLY);
            bool cut = out && ftruncate(out->fd, (off_t)off) == 0 && fsync(out->fd) == 0;
            err = errno;
            if (!cut)
                return Got::Unread;
            lg.tsize = off;
        }
    }
    lg.tfd.tail = fd;
    retail(lg);
    lg.written = lg.tail.size();
    return Got::Ok;
}

Got more_read(const std::string& path, More& m, bool rw, uint64_t me, bool& torn, int& err)
{
    FdRef fd = fd_open(path, O_RDONLY);
    struct stat st;
    if (!fd || fstat(fd->fd, &st) != 0) {
        err = errno;
        return !fd && (err == ENOENT || err == ENOTDIR) ? Got::None : Got::Unread;
    }
    uint64_t size = st.st_size < 0 ? 0 : (uint64_t)st.st_size;
    if (size < kMoreHead || size > kTailFile + kMoreHead)
        return Got::Bad;
    Window w(fd->fd, size);
    const uint8_t* p = w.at(0, kMoreHead);
    if (!p) {
        err = errno;
        return Got::Unread;
    }
    if (memcmp(p, kMoreMagic, 6) != 0 || take<uint32_t>(p + kMoreHead - 4) != crc32(p, kMoreHead - 4))
        return Got::Bad;
    m.card = take<uint64_t>(p + 6);
    m.epoch = take<uint64_t>(p + 14);
    m.join = take<uint64_t>(p + 22);
    m.tsize = take<uint64_t>(p + 30);
    m.size = kMoreHead;
    if (!rows_read(w, size, m.size, 0, [&](const Rec& r, uint64_t at) {
            m.rows.push_back(tail_row(r, (uint32_t)at));
            m.rows.back().more = true;
            m.hwm = std::max(m.hwm, r.hlc);
            if (me && r.origin == me)
                m.own = std::max(m.own, r.hlc);
        })) {
        err = errno;
        return Got::Unread;
    }
    if (m.size < size) {
        torn = true;
        fprintf(stderr, "funeos: chglog: %s torn at %llu of %llu bytes, cut there\n", path.c_str(),
                (unsigned long long)m.size, (unsigned long long)size);
        FdRef out = rw ? fd_open(path, O_WRONLY) : nullptr;
        if (rw && (!out || ftruncate(out->fd, (off_t)m.size) != 0 || fsync(out->fd) != 0)) {
            err = errno;
            return Got::Unread;
        }
    }
    m.fd = fd;
    return Got::Ok;
}

bool more_fits(const More& m, const Log& lg)
{
    uint64_t base = lg.base ? lg.base->pos : 0;
    return m.epoch == lg.h.epoch && m.tsize == lg.tsize && base <= m.join &&
           m.join == (lg.tail.empty() ? base : lg.tail.back().pos) && !m.rows.empty() && m.rows.front().pos > m.join;
}

void more_take(Log& lg, More& m)
{
    for (TailRow& r : m.rows)
        lg.tail.push_back(std::move(r));
    m.rows.clear();
    lg.h.pos = std::max(lg.h.pos, lg.tail.back().pos);
    lg.h.hwm = std::max(lg.h.hwm, m.hwm);
    lg.msize = m.size;
    lg.tfd.more = std::move(m.fd);
    retail(lg);
    lg.written = lg.tail.size();
}

bool pend_read(const std::string& path, Pend& pd)
{
    std::vector<uint8_t> b;
    if (!read_file(path, b, kPendRead) || b.size() < kFileHead || memcmp(b.data(), kPendMagic, 6) != 0)
        return false;
    pd.card = take<uint64_t>(b.data() + 6);
    pd.epoch = take<uint64_t>(b.data() + 14);
    size_t off = kFileHead;
    while (off < b.size() && pd.recs.size() < kLogPendMax) {
        Rec r;
        if (b[off] > 1 || !rec_parse(b.data() + off + 1, b.size() - off - 1, r) || r.pos <= pd.pos)
            break;
        pd.here_only.push_back(b[off]);
        pd.recs.emplace_back(b.begin() + (ptrdiff_t)(off + 1), b.begin() + (ptrdiff_t)(off + 1 + r.size()));
        pd.pos = r.pos;
        pd.hwm = std::max(pd.hwm, r.hlc);
        pd.bytes += 1 + r.size();
        off += 1 + r.size();
    }
    return pd.epoch != 0;
}

std::vector<uint8_t> pend_bytes(const Pend& pd)
{
    std::vector<uint8_t> b(kPendMagic, kPendMagic + 6);
    put_le(b, pd.card);
    put_le(b, pd.epoch);
    for (size_t i = 0; i < pd.recs.size(); i++) {
        b.push_back(pd.here_only[i]);
        b.insert(b.end(), pd.recs[i].begin(), pd.recs[i].end());
    }
    return b;
}

bool seen_read(const std::string& path, Seen& sn)
{
    std::vector<uint8_t> b;
    if (!read_file(path, b, 4096))
        return false;
    bool old = b.size() == kSeenOldBytes && memcmp(b.data(), kSeenOld, 6) == 0;
    size_t n = (old ? kSeenOldBytes : kSeenBytes) - 4;
    if ((!old && (b.size() != kSeenBytes || memcmp(b.data(), kSeenMagic, 6) != 0)) ||
        take<uint32_t>(b.data() + n) != crc32(b.data(), n))
        return false;
    sn.card = take<uint64_t>(b.data() + 6);
    sn.epoch = take<uint64_t>(b.data() + 14);
    sn.pos = take<uint64_t>(b.data() + 22);
    sn.hwm = take<uint64_t>(b.data() + 30);
    sn.rpos = old ? 0 : take<uint64_t>(b.data() + 38);
    return true;
}

std::vector<uint8_t> seen_bytes(const Seen& sn)
{
    std::vector<uint8_t> b(kSeenMagic, kSeenMagic + 6);
    put_le(b, sn.card);
    put_le(b, sn.epoch);
    put_le(b, sn.pos);
    put_le(b, sn.hwm);
    put_le(b, sn.rpos);
    put_le(b, crc32(b.data(), b.size()));
    return b;
}

std::string aside(const std::string& files, const char* name, uint64_t epoch)
{
    std::string from = files + name, dir = dir_of(from), leaf = base_of(from) + ".bad-";
    std::vector<std::string> old;
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d))
            if (strncmp(e->d_name, leaf.c_str(), leaf.size()) == 0)
                old.push_back(dir + "/" + e->d_name);
        closedir(d);
    }
    for (const std::string& o : old)
        ::unlink(o.c_str());
    char tag[24];
    snprintf(tag, sizeof tag, "%016llx", (unsigned long long)epoch);
    std::string to = from + ".bad-" + tag;
    if (rename_sync(from.c_str(), to.c_str()) == 0)
        return to;
    if (errno != ENOENT)
        fprintf(stderr, "funeos: chglog: %s not kept aside: %s\n", from.c_str(), strerror(errno));
    return "";
}

bool base_page(const Base& b, int ifd, int bfd, uint64_t after, size_t count, std::vector<LogRec>& out,
               uint64_t& last, bool& more)
{
    size_t rows = b.count(), lo = 0, hi = rows;
    auto pos_at = [&](size_t i, uint64_t& pos) {
        if (ifd < 0) {
            pos = b.rows[i].first;
            return true;
        }
        uint8_t r[8];
        if (!pread_all(ifd, r, 8, kIdxHead + (uint64_t)i * kIdxRow))
            return false;
        pos = take<uint64_t>(r);
        return true;
    };
    if (ifd < 0 && b.rows.size() != rows)
        return false;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        uint64_t pos;
        if (!pos_at(mid, pos))
            return false;
        if (pos <= after)
            lo = mid + 1;
        else
            hi = mid;
    }
    size_t end = std::min(rows, lo + count);
    std::vector<uint8_t> w(ifd < 0 ? 0 : (end - lo) * kIdxRow);
    if (!w.empty() && !pread_all(ifd, w.data(), w.size(), kIdxHead + (uint64_t)lo * kIdxRow))
        return false;
    for (size_t i = 0; i < end - lo; i++) {
        uint64_t pos = ifd < 0 ? b.rows[lo + i].first : take<uint64_t>(w.data() + i * kIdxRow);
        uint64_t off = ifd < 0 ? b.rows[lo + i].second : take<uint32_t>(w.data() + i * kIdxRow + 8);
        LogRec r;
        if (off >= b.tombs_at) {
            uint8_t t[kTomb];
            Tomb x;
            if (!pread_all(bfd, t, kTomb, off) || !tomb_parse(t, x))
                return false;
            tomb_out(x, r);
        } else {
            uint8_t h[kRecHead];
            if (!pread_all(bfd, h, kRecHead, off))
                return false;
            uint32_t len = take<uint32_t>(h + 9);
            if (len < kFixed || len > kLogEntryMax)
                return false;
            std::vector<uint8_t> rec(kRecHead + len + 4);
            Rec x;
            if (!pread_all(bfd, rec.data(), rec.size(), off) || !rec_parse(rec.data(), rec.size(), x))
                return false;
            rec_out(rec.data(), rec.size(), r);
        }
        last = pos;
        out.push_back(std::move(r));
    }
    more = end < rows;
    return true;
}

}

namespace {

constexpr char kMovesMagic[6] = {'F', 'D', 'C', 'L', 'V', '1'};
constexpr size_t kMovesMax = 16u << 20;

struct MoveRow {
    std::string from, to, album;
    uint16_t from_sub = 0, to_sub = 0;
    int64_t size = 0, mtime = 0;
    uint64_t from_album = 0, to_album = 0;
    bool ran = false;
};

void join_moves(std::vector<MoveRow>& all, std::vector<MoveRow> more)
{
    auto key = [](const std::string& path, uint16_t sub) { return path + '\n' + std::to_string(sub); };
    std::unordered_map<std::string, size_t> to, from;
    auto enter = [&](size_t i) {
        to.erase(key(all[i].from, all[i].from_sub));
        to[key(all[i].to, all[i].to_sub)] = i;
        from[key(all[i].from, all[i].from_sub)] = i;
    };
    for (size_t i = 0; i < all.size(); i++)
        enter(i);
    for (MoveRow& m : more) {
        auto same = to.find(key(m.to, m.to_sub));
        if (same != to.end() && all[same->second].from == m.from && all[same->second].from_sub == m.from_sub)
            continue;
        auto was = to.find(key(m.from, m.from_sub));
        auto left = from.find(key(m.to, m.to_sub));
        if (was == to.end() || (left != from.end() && left->second > was->second)) {
            all.push_back(std::move(m));
            enter(all.size() - 1);
            continue;
        }
        size_t i = was->second;
        m.from = all[i].from;
        m.from_sub = all[i].from_sub;
        m.from_album = all[i].from_album;
        to.erase(was);
        to[key(m.to, m.to_sub)] = i;
        all[i] = std::move(m);
    }
}

std::vector<uint8_t> moves_bytes(const std::vector<MoveRow>& all, uint64_t card)
{
    std::vector<uint8_t> b(kMovesMagic, kMovesMagic + 6);
    put_le(b, card);
    put_le(b, (uint32_t)all.size());
    for (const MoveRow& m : all) {
        put_str(b, m.from);
        put_str(b, m.to);
        put_str(b, m.album);
        put_le(b, m.from_sub);
        put_le(b, m.to_sub);
        put_le(b, m.size);
        put_le(b, m.mtime);
        put_le(b, m.from_album);
        put_le(b, m.to_album);
    }
    put_le(b, crc32(b.data(), b.size()));
    return b;
}

std::vector<MoveRow> moves_of(const std::vector<uint8_t>& b, uint64_t card)
{
    std::vector<MoveRow> all;
    if (b.size() < 22 || memcmp(b.data(), kMovesMagic, 6) != 0 || take<uint64_t>(b.data() + 6) != card ||
        take<uint32_t>(b.data() + b.size() - 4) != crc32(b.data(), b.size() - 4))
        return all;
    size_t at = 18, end = b.size() - 4;
    bool ok = true;
    auto raw = [&](auto& v) {
        ok = ok && at + sizeof v <= end;
        if (ok)
            memcpy(&v, b.data() + at, sizeof v);
        at += sizeof v;
    };
    auto str = [&](std::string& s) {
        uint16_t n = 0;
        raw(n);
        ok = ok && at + n <= end;
        if (ok)
            s.assign((const char*)b.data() + at, n);
        at += n;
    };
    for (uint32_t i = 0, n = take<uint32_t>(b.data() + 14); ok && i < n; i++) {
        MoveRow m;
        str(m.from);
        str(m.to);
        str(m.album);
        raw(m.from_sub);
        raw(m.to_sub);
        raw(m.size);
        raw(m.mtime);
        raw(m.from_album);
        raw(m.to_album);
        if (ok)
            all.push_back(std::move(m));
    }
    return ok ? all : std::vector<MoveRow>();
}

}

struct ChgScope {
    std::string root, dir, files;
    uint64_t id = 0, parent = 0, seed_epoch = 0, seen_pos = 0;
    int64_t refused_at = 0;
    dev_t dev = 0;
    uint32_t drops = 0, turn = 0;
    std::vector<uint64_t> lost;
    bool unit = false, area = false, usable = false, ro = false, gone = false, said = false, closed = false;
    bool compact_due = false, lists_said = false, over = false;
    int adding = 0;
    bool compared = false, full = false, dropped = false, lost_due = false;
    uint16_t owes = 0;
    bool looked = false;
    std::vector<MoveRow> moves;
    bool moves_in = false, moves_out = false, own_doubt = false;
    std::atomic<bool> want{false}, queued{false}, reopen{false}, head_due{false};
    LogState state = LogState::NotReady;
    std::unique_ptr<Log> log;
    std::shared_ptr<ChgRewrite> run;
    Pend pend, unfit;

    bool fixed() const { return unit || area; }
    uint16_t kinds() const { return unit ? kUnitKinds : area ? kAreaKinds : kCardKinds; }
    mode_t mode() const { return unit ? 0600 : 0644; }
    std::string pend_path() const { return dir + "/" + kLogPend; }
    void lose();
    void renew();
    void doubt()
    {
        drops++;
        dropped = true;
        lost_due = !unit;
    }
    void owe(uint8_t kind) { owes = (uint16_t)(owes | (has_kind(kWalkKinds, kind) || kind >= kLogKinds ? 0 : 1u << kind)); }
};

void ChgScope::lose()
{
    if (!log || log->tail.size() <= log->written)
        return;
    for (size_t i = log->written; i < log->tail.size(); i++) {
        const TailRow& r = log->tail[i];
        owe(r.kind);
        if (r.kind == (uint8_t)LogKind::File && !(r.flags & kLogGone) && lost.size() < kOwedMax)
            lost.push_back(r.key);
    }
    doubt();
}

void ChgScope::renew()
{
    over = closed = looked = compared = full = dropped = lost_due = lists_said = false;
    owes = 0;
    lost.clear();
    pend = Pend{};
    turn++;
}

namespace {

dev_t dev_of(const std::string& root)
{
    struct stat st;
    return !root.empty() && stat(root.c_str(), &st) == 0 ? st.st_dev : 0;
}

bool log_create(const ChgScope& s, Log& lg, uint64_t epoch)
{
    mode_t m = s.mode();
    lg.h.card = s.id;
    lg.h.epoch = epoch;
    lg.h.floor = 0;
    lg.h.seeds = (uint16_t)(s.kinds() | (s.unit ? 0 : kKnowsCovers));
    lg.h.inherit = 0;
    lg.h.inherit_pos = 0;
    lg.h.rfrom = lg.h.rto = lg.h.rlow = 0;
    lg.h.drops.clear();
    lg.tail.clear();
    lg.base.reset();
    lg.bfd.reset();
    lg.ifd.reset();
    retail(lg);
    std::vector<uint8_t> b(kBaseMagic, kBaseMagic + 6);
    put_le(b, epoch);
    put_le(b, (uint64_t)0);
    put_le(b, (uint32_t)0);
    put_le(b, (uint32_t)0);
    Rows rows;
    std::vector<uint8_t> h = head_bytes(lg.h);
    errno = 0;
    if (!mkdirs(dir_of(s.files + "head"), s.unit ? 0700 : 0755) ||
        !write_atomic(s.files + "base", b.data(), b.size(), "", m) || !idx_put(s.files + "idx", rows, epoch, 0, m) ||
        !tail_put(s.files, lg, m) || !write_atomic(s.files + "head", h.data(), h.size(), "", m))
        return false;
    auto nb = std::make_shared<Base>();
    nb->epoch = epoch;
    lg.base = nb;
    lg.bfd = fd_open(s.files + "base", O_RDONLY);
    lg.ifd = fd_open(s.files + "idx", O_RDONLY);
    return lg.bfd && lg.ifd;
}

}

struct ChgBuilt {
    std::shared_ptr<Base> base;
    FdRef bfd, ifd;
    TailFds tfd;
    Head h;
    size_t split = 0;
    std::vector<uint32_t> at;
    uint64_t tsize = 0, msize = 0;
    bool tail = false;
};

struct ChgRewrite {
    enum class Phase : uint8_t { Count, Rows, Tombs, Files };
    enum class Cat : uint8_t { Live, Store0, Unknown };
    struct Cand {
        uint64_t pos;
        size_t n;
    };

    const std::shared_ptr<Base> old;
    const std::vector<TailRow> tl;
    const Head hd;
    const std::string files;
    const mode_t mode;
    const int64_t from = clock_ms(CLOCK_MONOTONIC);
    std::map<KindKey, size_t> last;
    Phase phase = Phase::Count;
    Walk at;
    Out out;
    FdRef opened, keep;
    bool made = false;
    std::atomic<bool> lost{false};
    std::vector<Cand> gone, store0, unknown;
    std::vector<uint64_t> tombs;
    uint64_t total = 0, live = 0, unknown_bytes = 0;
    uint64_t gone_cut = 0, tomb_cut = 0, store_cut = 0, unknown_cut = 0;
    size_t nrec = 0;
    std::atomic<uint32_t> steps{0};
    Rows rows;
    std::shared_ptr<Base> nb = std::make_shared<Base>();
    uint64_t off = kBaseHead, top, floor;
    std::vector<std::pair<uint64_t, uint64_t>> drops;
    std::vector<uint8_t> copy;

    ChgRewrite(const ChgScope& s, std::shared_ptr<Base> b, std::vector<TailRow> tail, const Head& h)
        : old(std::move(b)), tl(std::move(tail)), hd(h), files(s.files), mode(s.mode()), top(old->pos), floor(h.floor),
          drops(h.drops)
    {
        for (size_t i = 0; i < tl.size(); i++)
            last[{tl[i].kind, tl[i].key}] = i;
        at.it = last.begin();
        if (!tl.empty())
            top = std::max(top, tl.back().pos);
    }

    static Cat cat(const Item& x)
    {
        if (x.kind >= kLogKinds)
            return Cat::Unknown;
        return !x.here && has_kind(kStoreKinds, x.kind) ? Cat::Store0 : Cat::Live;
    }

    bool same_rule(const Head& h) const { return h.rfrom == hd.rfrom && h.rto == hd.rto && h.rlow == hd.rlow; }
    bool moved(uint64_t origin, uint64_t hlc) const { return hd.rfrom && origin == hd.rfrom && hlc > hd.rlow; }
    bool collapse(const Item& x) const { return cat(x) == Cat::Live && (x.flags & kLogGone) && x.pos <= gone_cut; }

    void drop(uint64_t pos, uint64_t origin, uint64_t hlc)
    {
        floor = std::max(floor, pos);
        if (!origin)
            return;
        for (auto& d : drops)
            if (d.first == origin) {
                d.second = std::max(d.second, hlc);
                return;
            }
        drops.emplace_back(origin, hlc);
    }

    void count(const Item& x);
    bool cuts();
    void row(const Item& x);
    void tomb(const Item& x);
    ChgDone step(int bfd, const TailFds& tfd, const std::atomic<bool>& stop, int& err);
    ChgDone finish(const Head& now, const std::vector<TailRow>& after, const TailFds& tfd, bool keep,
                   const std::atomic<bool>& stop, ChgBuilt& built, int& err);
};

void ChgRewrite::count(const Item& x)
{
    if (x.tomb) {
        tombs.push_back(x.pos);
        total += kTomb;
        return;
    }
    total += x.n;
    nrec++;
    Cat c = cat(x);
    if (c == Cat::Unknown) {
        unknown.push_back({x.pos, x.n});
        unknown_bytes += x.n;
    } else if (c == Cat::Store0) {
        store0.push_back({x.pos, x.n});
    } else {
        live += x.n;
        if (x.flags & kLogGone)
            gone.push_back({x.pos, x.n});
    }
}

bool ChgRewrite::cuts()
{
    auto by_pos = [](const Cand& a, const Cand& b) { return a.pos < b.pos; };
    if (gone.size() > kLogRemovalsMax) {
        std::sort(gone.begin(), gone.end(), by_pos);
        for (size_t i = 0; i < gone.size() - kLogRemovalsMax; i++) {
            gone_cut = gone[i].pos;
            total -= gone[i].n - kTomb;
            live -= gone[i].n;
            tombs.push_back(gone[i].pos);
            nrec--;
        }
    }
    if (tombs.size() > kLogTombsMax) {
        size_t k = tombs.size() - kLogTombsMax - 1;
        std::nth_element(tombs.begin(), tombs.begin() + (ptrdiff_t)k, tombs.end());
        tomb_cut = tombs[k];
        total -= (uint64_t)(k + 1) * kTomb;
    }
    uint64_t cap = std::max(kLogCapMin, 2 * live);
    if (total * 4 >= cap * 3) {
        std::sort(store0.begin(), store0.end(), by_pos);
        for (const Cand& c : store0) {
            if (total * 4 < cap * 3)
                break;
            store_cut = c.pos;
            total -= c.n;
            nrec--;
        }
    }
    if (unknown_bytes > kLogUnknownMax) {
        std::sort(unknown.begin(), unknown.end(), by_pos);
        for (const Cand& c : unknown) {
            if (unknown_bytes <= kLogUnknownMax)
                break;
            unknown_cut = c.pos;
            unknown_bytes -= c.n;
            total -= c.n;
            nrec--;
        }
    }
    if (nrec > kRecMax || kBaseHead + total > kBaseMax)
        return false;
    rows.reserve(nrec + std::min(tombs.size(), kLogTombsMax));
    nb->offs.reserve(nrec);
    std::vector<Cand>().swap(gone);
    std::vector<Cand>().swap(store0);
    std::vector<Cand>().swap(unknown);
    std::vector<uint64_t>().swap(tombs);
    return true;
}

void ChgRewrite::row(const Item& x)
{
    if (x.tomb || collapse(x))
        return;
    Cat c = cat(x);
    if ((c == Cat::Unknown && x.pos <= unknown_cut) || (c == Cat::Store0 && x.pos <= store_cut)) {
        drop(x.pos, x.origin, x.hlc);
        return;
    }
    nb->offs.push_back((uint32_t)off);
    rows.emplace_back(x.pos, (uint32_t)off);
    if (moved(x.origin, x.hlc)) {
        copy.assign(x.p, x.p + x.n);
        memcpy(copy.data() + 25, &hd.rto, sizeof hd.rto);
        uint32_t crc = crc32(copy.data(), copy.size() - 4);
        memcpy(copy.data() + copy.size() - 4, &crc, sizeof crc);
        out.put(copy.data(), copy.size());
    } else {
        out.put(x.p, x.n);
    }
    off += x.n;
}

void ChgRewrite::tomb(const Item& x)
{
    if (!x.tomb && !collapse(x))
        return;
    Tomb tb;
    tb.pos = x.pos;
    tb.kind = x.kind;
    tb.key = x.key;
    tb.hlc = x.hlc;
    tb.origin = moved(x.origin, x.hlc) ? hd.rto : x.origin;
    if (tb.pos <= tomb_cut) {
        drop(tb.pos, tb.origin, tb.hlc);
        return;
    }
    std::vector<uint8_t> bt = tomb_bytes(tb);
    rows.emplace_back(tb.pos, (uint32_t)off);
    out.put(bt.data(), bt.size());
    off += kTomb;
    nb->ntomb++;
}

ChgDone ChgRewrite::step(int bfd, const TailFds& tfd, const std::atomic<bool>& stop, int& err)
{
    int64_t until = clock_ms(CLOCK_MONOTONIC) + kStepMs;
    steps++;
    errno = 0;
    if (!made && phase == Phase::Count && !at.ri && !at.ti) {
        uint64_t tail_size = 0;
        for (const TailRow& r : tl)
            tail_size += r.len;
        struct statvfs v;
        if (statvfs(dir_of(files + "base").c_str(), &v) != 0 ||
            (uint64_t)v.f_bavail * v.f_frsize < old->size + tail_size + kCompactRoom)
            return ChgDone::Room;
    }
    if (phase == Phase::Rows && !made) {
        made = true;
        std::vector<uint8_t> zero(kBaseHead, 0);
        if (!out.open(files + "base", mode)) {
            err = errno;
            return ChgDone::Fail;
        }
        opened = fd_open(out.tmp(), O_RDONLY);
        out.put(zero.data(), zero.size());
    } else if (phase != Phase::Count && !out.again()) {
        err = errno;
        return !err || err == ENOENT ? ChgDone::Lost : ChgDone::Fail;
    }
    ChgDone r = walk(at, *old, bfd, tl, tfd, last, stop, until, [this](const Item& x) {
        phase == Phase::Count ? count(x) : phase == Phase::Rows ? row(x) : tomb(x);
    });
    err = errno;
    if (phase != Phase::Count) {
        errno = 0;
        if (!out.rest()) {
            err = errno ? errno : err;
            return ChgDone::Fail;
        }
    }
    if (r != ChgDone::Ok)
        return r;
    if (phase == Phase::Count && !cuts())
        return ChgDone::Cap;
    if (phase == Phase::Rows)
        nb->tombs_at = off;
    phase = phase == Phase::Count ? Phase::Rows : phase == Phase::Rows ? Phase::Tombs : Phase::Files;
    at = Walk{0, 0, last.begin()};
    return ChgDone::More;
}

ChgDone ChgRewrite::finish(const Head& now, const std::vector<TailRow>& after, const TailFds& tfd, bool keep,
                           const std::atomic<bool>& stop, ChgBuilt& built, int& err)
{
    while (drops.size() > kLogDropsMax)
        drops.erase(std::min_element(drops.begin(), drops.end(),
                                     [](const std::pair<uint64_t, uint64_t>& a,
                                        const std::pair<uint64_t, uint64_t>& b) { return a.second < b.second; }));
    Head nh = now;
    nh.floor = std::max(nh.floor, floor);
    nh.drops = drops;
    nh.pos = std::max(nh.pos, top);
    std::vector<uint8_t> hb(kBaseMagic, kBaseMagic + 6), head = head_bytes(nh);
    put_le(hb, nh.epoch);
    put_le(hb, top);
    put_le(hb, (uint32_t)nb->offs.size());
    put_le(hb, nb->ntomb);
    std::string base = files + "base";
    errno = 0;
    if (!out.again()) {
        err = errno;
        return !err || err == ENOENT ? ChgDone::Lost : ChgDone::Fail;
    }
    bool ok = !stop.load() && out.patch(0, hb.data(), hb.size()) &&
              write_atomic(files + "head", head.data(), head.size(), "", mode) && out.done() &&
              idx_put(files + "idx", rows, nh.epoch, top, mode) &&
              tail_write(files, nh, top, after, tfd, mode, built.at, built.split, built.tsize, built.msize,
                         keep);
    built.tail = ok;
    if (ok && nh.rfrom) {
        nh.rfrom = nh.rto = nh.rlow = 0;
        head = head_bytes(nh);
        ok = write_atomic(files + "head", head.data(), head.size(), "", mode);
    }
    int e = errno;
    if (built.tail)
        built.tfd.tail = fd_open(files + "tail", O_RDWR | O_APPEND);
    if (built.tail && built.msize)
        built.tfd.more = fd_open(files + "more", O_RDWR | O_APPEND);
    if (!ok)
        errno = e;
    if (ok) {
        built.bfd = fd_open(base, O_RDONLY);
        built.ifd = fd_open(files + "idx", O_RDONLY);
        ok = built.tfd && (!built.msize || built.tfd.more) && built.bfd && built.ifd;
    }
    if (!ok) {
        err = errno;
        return stop.load() ? ChgDone::Stop : ChgDone::Fail;
    }
    nb->epoch = nh.epoch;
    nb->pos = top;
    nb->size = off;
    built.base = nb;
    built.h = nh;
    return ChgDone::Ok;
}

namespace {

struct OwedRow {
    uint64_t key = 0;
    int64_t size = 0, mtime = 0;
    bool present = true, cue = false;
    std::string path;
};

struct Owed {
    std::vector<OwedRow> rows;
    uint64_t stamp = 0;
    bool over = false, pending = false;

    void sort()
    {
        std::sort(rows.begin(), rows.end(), [](const OwedRow& a, const OwedRow& c) {
            return a.key != c.key ? a.key < c.key : a.mtime < c.mtime;
        });
    }
    void add(const std::vector<uint64_t>& lost)
    {
        for (uint64_t k : lost)
            rows.push_back({k, 0, kNoTime, true, false, {}});
        sort();
        auto same = [](const OwedRow& a, const OwedRow& c) { return a.key == c.key; };
        rows.erase(std::unique(rows.begin(), rows.end(), same), rows.end());
    }
    static Owed get(const std::string& path, uint64_t card)
    {
        Owed o;
        std::vector<uint8_t> b;
        if (!read_file(path, b, kOwedHead + kOwedMax * kOwedRow + 4) || b.size() < kOwedOldHead + 4)
            return o;
        bool old = memcmp(b.data(), kOwedOld, 6) == 0;
        size_t head = old ? kOwedOldHead : kOwedHead, end = b.size() - 4;
        if ((!old && memcmp(b.data(), kOwedMagic, 6) != 0) || end < head || (end - head) % kOwedRow != 0 ||
            take<uint64_t>(b.data() + 6) != card || take<uint32_t>(b.data() + end) != crc32(b.data(), end))
            return o;
        o.over = b[14] & kOwedOver;
        o.pending = b[14] & kOwedPending;
        o.stamp = old ? 0 : take<uint64_t>(b.data() + 15);
        for (size_t at = head; at < end; at += kOwedRow)
            o.rows.push_back({take<uint64_t>(b.data() + at), take<int64_t>(b.data() + at + 8),
                              take<int64_t>(b.data() + at + 16), b[at + 24] != 0, false, {}});
        o.sort();
        return o;
    }
    void put(const std::string& path, uint64_t card) const
    {
        bool past = over || rows.size() > kOwedMax;
        std::vector<uint8_t> b(kOwedMagic, kOwedMagic + 6);
        put_le(b, card);
        b.push_back((uint8_t)((past ? kOwedOver : 0) | (pending ? kOwedPending : 0)));
        put_le(b, stamp);
        for (size_t i = 0; !past && i < rows.size(); i++) {
            put_le(b, rows[i].key);
            put_le(b, rows[i].size);
            put_le(b, rows[i].mtime);
            b.push_back(rows[i].present ? 1 : 0);
        }
        put_le(b, crc32(b.data(), b.size()));
        errno = 0;
        if (!write_atomic(path, b.data(), b.size(), "", board::kDataMode))
            fprintf(stderr, "funeos: chglog: %s not written: %s\n", path.c_str(), strerror(errno ? errno : EIO));
    }
};

}

struct ChgLog::Recon {
    struct File {
        uint64_t key = 0, pos = 0, size = 0, dir = 0, origin = 0;
        int64_t mtime = 0;
        uint32_t crc = 0;
        uint8_t type = 0;
        bool here = false, gone = false;
    };
    using Read = OwedRow;
    struct Level {
        std::string dir;
        std::unordered_set<std::string> names;
        bool read = false;
    };
    using Move = MoveRow;
    LogDiff d;
    ScopeRef s;
    std::vector<Move> moves;
    std::vector<File> table;
    std::vector<Read> now, prev;
    Owed owed, owe;
    std::vector<SideFile> side;
    std::vector<uint64_t> moved, keys, dirs, drop;
    std::vector<std::pair<std::string, std::string>> lrcs;
    std::unordered_set<uint32_t> offs;
    std::unordered_map<uint64_t, LogRec> lists;
    std::unordered_map<uint64_t, size_t> froms;
    std::unordered_map<std::string, std::vector<uint64_t>> rows;
    std::unordered_set<uint64_t> listed;
    std::vector<std::string> left;
    std::vector<std::string> lrc_dirs;
    std::vector<uint64_t> lrc_walked;
    std::vector<Level> levels;
    std::string met, met_to;
    uint64_t seen = 0, top = 0, after = 0, me = 0;
    uint32_t track = 0, drops = 0, turn = 0, holds = 0;
    int phase = 0, then = 0;
    size_t at = 0, list_bytes = 0;
    bool seed = false, inherit = false, first = true, filed = false, dropped = false, redo = false, stale = false, again = false;
    bool covered = false, lrc_listed = false, lrc_part = false, waits = false, ran_known = false;
    bool clean = true, lists_clean = true, lists_read = true;
    std::map<std::string, std::vector<uint64_t>> raw;
    std::set<std::string> raw_want;
    std::vector<std::string> doubts;
    size_t raw_at = 0;
    bool raw_off = false, raw_fail = false, unsure = false;

    const File* file(uint64_t key) const
    {
        auto it =
            std::lower_bound(table.begin(), table.end(), key, [](const File& f, uint64_t k) { return f.key < k; });
        return it != table.end() && it->key == key ? &*it : nullptr;
    }
    uint64_t stamp() const { return d.now ? d.now->head().paths_stamp : 0; }
    static const Read* read(const std::vector<Read>& v, uint64_t key)
    {
        auto it = std::lower_bound(v.begin(), v.end(), key, [](const Read& r, uint64_t k) { return r.key < k; });
        return it != v.end() && it->key == key ? &*it : nullptr;
    }
    bool took(uint64_t to)
    {
        if (read(now, to))
            return true;
        for (size_t i = froms.empty() ? 0 : moves.size(); i < moves.size(); i++)
            froms[hash64(moves[i].from)] = i;
        auto it = froms.find(to);
        return it != froms.end() && it->second > at;
    }
    bool unread(const std::string& rel) const { return not_read_has(d.not_read, rel); }
    bool full() const { return d.status == ScanStatus::Done && !d.faults && d.not_read.empty(); }
    bool removals() const
    {
        return !d.read_only && !d.faults && d.status == ScanStatus::Done && (d.tracks || d.not_read.empty());
    }
    bool named(const std::string& root, const std::string& rel);
    int raw_says(const std::string& rel, std::string& at) const;
    void doubt(const std::string& entry);
    void shed(LogDiff& of) const;
    bool held(const std::string& name, LogBy& by) const
    {
        for (size_t end = d.hint ? name.size() : 0; end;) {
            auto it = d.hint->find(name.substr(0, end));
            if (it != d.hint->end()) {
                by = it->second;
                return true;
            }
            end = name.rfind('/', end - 1);
            end = end == std::string::npos ? 0 : end;
        }
        return false;
    }
    LogProv prov(const std::string& name) const
    {
        LogProv p;
        held(name, p.by_kind);
        return p;
    }
};

std::vector<uint8_t> log_bytes(const LogEntry& e)
{
    std::vector<uint8_t> b(4, 0);
    b.push_back(e.version);
    b.push_back((uint8_t)e.kind);
    b.push_back(e.item.flags);
    b.push_back(e.clock);
    put_le(b, e.hlc);
    put_le(b, e.origin);
    put_le(b, e.key);
    put_le(b, e.item.size);
    put_le(b, e.item.mtime);
    put_le(b, e.item.crc);
    b.insert(b.end(), e.item.sha256.begin(), e.item.sha256.end());
    put_le(b, e.item.moved);
    b.push_back((uint8_t)e.prov.by_kind);
    put_le(b, e.prov.by);
    put_le(b, e.prov.at);
    put_str(b, e.item.name);
    put_str(b, e.prov.source);
    put_str(b, e.prov.credit);
    put_str(b, e.item.value);
    uint32_t len = (uint32_t)(b.size() - 4);
    memcpy(b.data(), &len, sizeof len);
    return b;
}

bool log_parse(const std::vector<uint8_t>& b, LogEntry& e)
{
    const uint8_t* p = b.data();
    size_t n = b.size();
    if (n < 4 + kFixed || n - 4 > kLogEntryMax || take<uint32_t>(p) != n - 4 || !p[4])
        return false;
    e.version = p[4];
    e.kind = (LogKind)p[5];
    e.item.flags = p[6];
    e.clock = p[7];
    e.hlc = take<uint64_t>(p + 8);
    e.origin = take<uint64_t>(p + 16);
    e.key = take<uint64_t>(p + 24);
    e.item.size = take<uint64_t>(p + 32);
    e.item.mtime = take<int64_t>(p + 40);
    e.item.crc = take<uint32_t>(p + 48);
    memcpy(e.item.sha256.data(), p + 52, e.item.sha256.size());
    e.item.moved = take<uint64_t>(p + 84);
    e.prov.by_kind = (LogBy)p[92];
    e.prov.by = take<uint64_t>(p + 93);
    e.prov.at = take<int64_t>(p + 101);
    size_t at = 109;
    auto str = [&](std::string& s, size_t cap) {
        if (at + 2 > n)
            return false;
        size_t k = take<uint16_t>(p + at);
        at += 2;
        if (k > cap || at + k > n)
            return false;
        s.assign((const char*)p + at, k);
        at += k;
        return true;
    };
    return str(e.item.name, kLogNameMax) && str(e.prov.source, kLogMetaMax) && str(e.prov.credit, kLogMetaMax) &&
           str(e.item.value, kLogValueMax) && (!has_kind(kPathKinds, p[5]) || card_rel_ok(e.item.name));
}

bool log_key(LogKind kind, const std::string& name, const std::string& value, uint64_t& key)
{
    const uint8_t* v = (const uint8_t*)value.data();
    switch (kind) {
    case LogKind::File:
    case LogKind::Playlist:
    case LogKind::Lyric:
    case LogKind::Offset:
    case LogKind::Preset:
    case LogKind::EqFile:
    case LogKind::Setting:
    case LogKind::Pin:
    case LogKind::Book:
    case LogKind::Cover:
        key = hash64(name);
        return true;
    case LogKind::Artist:
    case LogKind::Source:
        key = artist_key(name);
        return true;
    case LogKind::History:
        if (value.size() < 8)
            return false;
        key = hash64(name, take<uint64_t>(v));
        return true;
    case LogKind::ArtBlock: {
        if (value.size() < 9)
            return false;
        std::vector<uint8_t> b;
        put_le(b, artist_key(name));
        b.insert(b.end(), v, v + 8);
        key = hash64(std::string_view((const char*)b.data(), b.size()));
        return true;
    }
    case LogKind::PlRow: {
        if (value.size() < 2)
            return false;
        size_t n = take<uint16_t>(v);
        if (value.size() < 2 + n + 4 + 8)
            return false;
        key = hash64(name + "\n" + value.substr(2, n) + "\n" + std::to_string(take<uint32_t>(v + 2 + n)));
        return true;
    }
    }
    return false;
}

std::vector<std::string> path_of(const Snapshot& s, const std::vector<uint64_t>& ids)
{
    std::vector<uint32_t> tracks = link_tracks(s, ids);
    std::vector<std::string> paths, out(ids.size());
    std::vector<uint8_t> ok;
    if (!s.paths(tracks, paths, ok))
        return out;
    for (size_t i = 0; i < ids.size(); i++)
        if (ok[i])
            out[i] = track_key(paths[i], track_sub(s.track(tracks[i])));
    return out;
}

std::string book_join(const std::string& head, const std::string& file)
{
    std::string v = head.substr(0, kBookHead);
    v.resize(kBookHead, '\0');
    v.push_back((char)(file.size() & 0xFF));
    v.push_back((char)((file.size() >> 8) & 0xFF));
    v += file.substr(0, 0xFFFF);
    return v;
}

bool book_split(const std::string& value, std::string& head, std::string& file)
{
    if (value.size() < kBookHead + 2)
        return false;
    size_t n = (uint8_t)value[kBookHead] | (size_t)(uint8_t)value[kBookHead + 1] << 8;
    if (value.size() != kBookHead + 2 + n)
        return false;
    head = value.substr(0, kBookHead);
    file = value.substr(kBookHead + 2);
    return true;
}

std::vector<uint64_t> track_of(const Snapshot& s, const std::vector<std::string>& keys)
{
    std::vector<uint64_t> out(keys.size(), 0);
    std::unordered_map<std::string, std::vector<size_t>> want;
    for (size_t i = 0; i < keys.size(); i++)
        want[keys[i]].push_back(i);
    std::vector<uint32_t> slice;
    std::vector<std::string> paths;
    std::vector<uint8_t> ok;
    for (uint32_t first = 0; first < s.tracks() && !want.empty(); first += kSlice) {
        slice.clear();
        for (uint32_t t = first; t < s.tracks() && t - first < kSlice; t++)
            slice.push_back(t);
        if (!s.paths(slice, paths, ok))
            break;
        for (size_t j = 0; j < slice.size(); j++) {
            if (!ok[j])
                continue;
            auto it = want.find(track_key(paths[j], track_sub(s.track(slice[j]))));
            if (it == want.end())
                continue;
            for (size_t i : it->second)
                out[i] = s.track(slice[j]).id;
            want.erase(it);
        }
    }
    return out;
}

bool ChgLog::hooks_before_wire(LogHooks h)
{
    std::lock_guard<std::mutex> l(mu_);
    if (wired_)
        return false;
    hooks_ = std::move(h);
    return true;
}

ChgLog::ScopeRef ChgLog::scope(uint64_t card, uint8_t kind) const
{
    bool unit = kind < kLogKinds ? has_kind(kUnitKinds, kind) : !card;
    if (unit)
        return card ? ScopeRef() : unit_;
    if (card && card_ && card_->id == card)
        return card_;
    bool in = kind >= kLogKinds || has_kind(kAreaKinds, kind);
    return card && in && area_ && area_->id == card ? area_ : ScopeRef();
}

bool ChgLog::parked(const ChgScope& s) const { return !s.fixed() && hold_; }

const std::atomic<bool>& ChgLog::stop_of(const ChgScope& s) const { return s.fixed() ? kNever : hold_; }

void ChgLog::enter(const ChgScope& s)
{
    if (s.fixed())
        return;
    in_.push_back(self_tid());
    tid_ = in_.front();
}

void ChgLog::leave(const ChgScope& s)
{
    if (s.fixed())
        return;
    auto it = std::find(in_.begin(), in_.end(), self_tid());
    if (it != in_.end())
        in_.erase(it);
    tid_ = in_.empty() ? 0 : in_.front();
}

uint64_t ChgLog::top(const ChgScope& s) const { return std::max(s.log ? s.log->h.hwm : 0, s.pend.hwm); }

void ChgLog::wire(Persist& p, const std::string& unit_files)
{
    std::lock_guard<std::mutex> l(mu_);
    wired_ = true;
    persist_ = &p;
    unit_ = std::make_shared<ChgScope>();
    unit_->unit = true;
    unit_->usable = true;
    unit_->files = unit_files;
    unit_->want = true;
    open(unit_);
}

void ChgLog::mount(const std::string& root, const std::string& dir, const CardPin& pin)
{
    auto s = std::make_shared<ChgScope>();
    s->root = root;
    s->dir = dir;
    s->id = pin.id;
    s->parent = pin.parent;
    s->files = root + "/" + kCardDir + "/" + kLogDir + "/";
    s->usable = pin.id && pin.state != CardIdState::IoError && !dir.empty();
    std::lock_guard<std::mutex> l(mu_);
    if (s->id && area_ && area_->id == s->id) {
        fprintf(stderr, "funeos: chglog: the card has the id of the internal storage, no log on it\n");
        s->id = 0;
        s->usable = false;
    }
    if (card_) {
        part(card_);
        card_->gone = true;
    }
    card_ = s;
    recon_late_[0].reset();
    if (recon_next_[0] && recon_next_[0]->d.card != s->id)
        recon_next_[0].reset();
    if (recon_next_[0])
        recon_next_[0]->d.hint.reset();
    s->want = s->usable;
    open(s);
    named_++;
}

void ChgLog::mount_area(const std::string& root, const std::string& dir, uint64_t id)
{
    auto s = std::make_shared<ChgScope>();
    s->root = root;
    s->dir = dir;
    s->id = id;
    s->files = root + "/" + kCardDir + "/" + kLogDir + "/";
    s->area = true;
    s->usable = id && !root.empty() && !dir.empty();
    std::lock_guard<std::mutex> l(mu_);
    if (id && card_ && card_->id == id) {
        fprintf(stderr, "funeos: chglog: the card has the id of the internal storage, no log on it\n");
        part(card_);
        card_->gone = true;
        card_.reset();
    }
    if (area_) {
        part(area_);
        area_->gone = true;
    }
    area_ = s;
    s->want = s->usable;
    open(s);
}

void ChgLog::forsake(ChgScope& s)
{
    if (!s.run)
        return;
    log_event("funeos: chglog: %s not written new, the card is let go, stopped after %u steps\n", s.files.c_str(),
              s.run->steps.load());
    s.run->keep.reset();
    s.run.reset();
    s.compact_due = true;
}

void ChgLog::part(const ScopeRef& s)
{
    if (!s->gone && !s->ro)
        s->lose();
    if (s->lost_due && persist_)
        persist_->call([this, s] { lost_put(s); });
}

void ChgLog::hold(bool gone)
{
    std::lock_guard<std::mutex> l(mu_);
    hold_ = true;
    holds_++;
    if (!card_) {
        kick();
        return;
    }
    if (gone) {
        if (card_->refused_at && clock_ms(CLOCK_MONOTONIC) - card_->refused_at <= kPullMs &&
            refused_id_[0] == card_->id && refused_[0] > 0)
            refused_[0]--;
        part(card_);
        card_->gone = true;
        card_->refused_at = 0;
    }
    forsake(*card_);
    if (card_->log && (card_->log->bfd || card_->log->ifd || card_->log->tfd)) {
        card_->log->bfd.reset();
        card_->log->ifd.reset();
        card_->log->tfd.reset();
        card_->closed = true;
    }
    kick();
}

bool ChgLog::held()
{
    std::lock_guard<std::mutex> l(mu_);
    return !hold_ || in_.empty();
}

void ChgLog::drop_card()
{
    std::lock_guard<std::mutex> l(mu_);
    if (!card_ || card_->gone)
        return;
    part(card_);
    card_->gone = true;
    forsake(*card_);
    if (card_->log) {
        card_->log->bfd.reset();
        card_->log->ifd.reset();
        card_->log->tfd.reset();
    }
}

void ChgLog::resume()
{
    std::lock_guard<std::mutex> l(mu_);
    hold_ = false;
    if (!card_ || card_->gone)
        return;
    if (card_->closed && !card_->over)
        card_->reopen = true;
    open(card_);
    kick();
}

void ChgLog::audible(bool on)
{
    if (audible_.exchange(on) == on || on)
        return;
    {
        std::lock_guard<std::mutex> l(mu_);
        for (const ScopeRef& s : {card_, area_})
            if (s && !s->gone && !s->ro && s->log &&
                (s->log->bytes >= kLogTailMax || s->state == LogState::Full || s->compact_due))
                schedule(s);
        for (bool area : {false, true})
            if (recon_late_[area] && !recon_next_[area])
                recon_next_[area] = std::move(recon_late_[area]);
        kick();
    }
    if (log_ready)
        log_ready();
}

void ChgLog::ready()
{
    std::lock_guard<std::mutex> l(mu_);
    for (const ScopeRef& s : {card_, area_, unit_})
        if (s)
            open(s);
}

void ChgLog::open(const ScopeRef& s)
{
    if (s->gone || !persist_ || parked(*s))
        return;
    if (s->reopen.exchange(false)) {
        job(s, s->files + "head", [this, s] { reopen_job(s); }, [s] { s->reopen = true; });
        return;
    }
    if (!ident_.unit() || !s->want.exchange(false))
        return;
    job(s, s->files + "head", [this, s] { open_job(s); }, [s] { s->want = true; });
}

void ChgLog::retry(const ScopeRef& s)
{
    std::lock_guard<std::mutex> l(mu_);
    s->want = !s->gone;
}

void ChgLog::refuse(const ScopeRef& s, const std::string& what, int err, bool head)
{
    std::lock_guard<std::mutex> l(mu_);
    s->state = LogState::NotReady;
    if (head && !s->unit && !s->gone) {
        refused_[s->area] = refused_id_[s->area] == s->id ? refused_[s->area] + 1 : 1;
        refused_id_[s->area] = s->id;
        s->refused_at = clock_ms(CLOCK_MONOTONIC);
    }
    if (!s->gone)
        fprintf(stderr, "funeos: chglog: %s not read or written: %s, no log this mount\n", what.c_str(),
                strerror(err ? err : EIO));
}

void ChgLog::open_job(const ScopeRef& s)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        if (s->gone)
            return;
        if (parked(*s)) {
            s->want = true;
            return;
        }
        enter(*s);
    }
    open_io(s);
    std::lock_guard<std::mutex> l(mu_);
    leave(*s);
}

void ChgLog::open_io(const ScopeRef& s)
{
    const std::atomic<bool>& stop = stop_of(*s);
    struct statvfs v;
    bool ro = !s->unit && statvfs(s->root.c_str(), &v) == 0 && (v.f_flag & ST_RDONLY);
    auto lg = std::make_unique<Log>();
    uint64_t me = ident_.unit(), ceiling = ident_.ceiling(), own = 0, ep = 0;
    int err = 0;
    bool rewrite = true, forced, over;
    dev_t dev = dev_of(s->root);
    {
        std::lock_guard<std::mutex> l(mu_);
        over = s->over;
        forced = !s->unit && refused_id_[s->area] == s->id && refused_[s->area] >= kHeadTries;
    }
    Got h = forced ? Got::Bad : head_read(s->files + "head", lg->h, err), b = Got::None, t = Got::None;
    if (over && h == Got::Ok) {
        lg = std::make_unique<Log>();
        h = Got::Bad;
    }
    bool cut = false;
    More mo;
    Got mg = Got::None;
    if (h == Got::Ok && (b = base_read(s->files + "base", *lg, me, own, err, stop)) == Got::Ok)
        t = tail_read(s->files + "tail", *lg, !ro, me, own, rewrite, cut, err);
    if (b == Got::Ok && t != Got::Unread) {
        mg = more_read(s->files + "more", mo, !ro, me, cut, err);
        if (mg == Got::Ok && !ident_.plausible(mo.hwm)) {
            mo = More{};
            mg = Got::Bad;
        }
        if (mg == Got::Ok)
            own = std::max(own, mo.own);
    }
    if (b == Got::Stop) {
        retry(s);
        return;
    }
    if (h == Got::Unread || b == Got::Unread || t == Got::Unread || mg == Got::Unread) {
        refuse(s, s->files, err, h == Got::Unread);
        return;
    }
    if (!ident_.plausible(lg->h.hwm)) {
        fprintf(stderr, "funeos: chglog: %s is stamped past this unit's clock\n", s->files.c_str());
        lg = std::make_unique<Log>();
        h = Got::Bad;
        own = 0;
    }
    bool had = h == Got::Ok && b == Got::Ok;
    Pend pd;
    if (!s->unit && over && ::unlink(s->pend_path().c_str()) == 0)
        fsync_dir(s->dir);
    if (!s->unit && !over && pend_read(s->pend_path(), pd) && pd.card != s->id) {
        if (s->parent && pd.card == s->parent) {
            pd.card = s->id;
        } else {
            fprintf(stderr, "funeos: chglog: %s names card %016llx, left out\n", s->pend_path().c_str(),
                    (unsigned long long)pd.card);
            pd = Pend{};
        }
    }
    if (!ident_.plausible(pd.hwm)) {
        Pend kept;
        kept.card = pd.card;
        kept.epoch = pd.epoch;
        kept.pos = pd.pos;
        kept.dirty = true;
        for (size_t i = 0; i < pd.recs.size(); i++) {
            uint64_t hlc = take<uint64_t>(pd.recs[i].data() + 17);
            if (!ident_.plausible(hlc))
                continue;
            kept.hwm = std::max(kept.hwm, hlc);
            kept.bytes += 1 + pd.recs[i].size();
            kept.here_only.push_back(pd.here_only[i]);
            kept.recs.push_back(std::move(pd.recs[i]));
        }
        fprintf(stderr, "funeos: chglog: %s has %zu entries stamped past this unit's clock, left out\n",
                s->pend_path().c_str(), pd.recs.size() - kept.recs.size());
        pd = std::move(kept);
    }
    for (const auto& r : pd.recs)
        if (me && take<uint64_t>(r.data() + 25) == me)
            own = std::max(own, take<uint64_t>(r.data() + 17));
    bool clashed = s->unit && me && own > ceiling;
    if (!s->unit && me && own > ceiling && ident_.see(Stamp{own, 0}))
        ceiling = ident_.ceiling();
    if (!s->unit && me && own > ceiling) {
        refuse(s, s->files, EINVAL, false);
        return;
    }
    if (ro || h == Got::Newer) {
        if (!had || t != Got::Ok)
            lg.reset();
        if ((!lg && !ident_.epoch(ep)) || (!pd.epoch && !ident_.epoch(pd.epoch))) {
            retry(s);
            return;
        }
        pd.card = s->id;
        if (lg && !idx_ok(s->files + "idx", *lg->base, lg->bfd->fd, lg->ifd))
            idx_rows(*lg->base, lg->bfd->fd, lg->base->rows);
        if (!ident_.see(Stamp{std::max(lg ? lg->h.hwm : 0, pd.hwm), 0})) {
            int e = errno;
            if (ident_.unit())
                refuse(s, s->files, e, false);
            else
                retry(s);
            return;
        }
        if (lg) {
            lg->vpos = lg->h.pos;
            lg->vhwm = lg->h.hwm;
            if (mg == Got::Ok && !rewrite && more_fits(mo, *lg))
                more_take(*lg, mo);
            lg->dpos = lg->h.pos;
        }
        Seen sn;
        uint64_t rpos = lg && seen_read(s->dir + "/" + kLogSeen, sn) && sn.card == lg->h.card &&
                                sn.epoch == lg->h.epoch && lg->h.pos >= sn.pos && lg->h.hwm >= sn.hwm
                            ? sn.rpos
                            : 0;
        {
            std::lock_guard<std::mutex> l(mu_);
            if (s->gone)
                return;
            if (over)
                s->renew();
            if (lg && parked(*s)) {
                lg->bfd.reset();
                lg->ifd.reset();
                lg->tfd.reset();
                s->closed = true;
            }
            s->seen_pos = rpos;
            s->dev = dev;
            s->ro = true;
            s->log = std::move(lg);
            s->pend = std::move(pd);
            s->seed_epoch = ep;
            s->state = LogState::Pending;
            if (refused_id_[s->area] == s->id)
                refused_[s->area] = 0;
        }
        if (clashed)
            ident_.clash();
        log_event("funeos: chglog: %s read only, its entries kept in %s\n", s->root.c_str(), s->pend_path().c_str());
        seen(s);
        return;
    }
    Seen sn;
    bool met = had && !s->unit && seen_read(s->dir + "/" + kLogSeen, sn) && sn.card == lg->h.card;
    bool known = met && sn.epoch == lg->h.epoch;
    bool roll = known && (lg->h.pos < sn.pos || lg->h.hwm < sn.hwm);
    bool rehead = had && !s->unit && lg->h.card != s->id;
    bool renew = had && t != Got::Ok;
    bool older = had && !s->unit && !(lg->h.seeds & kKnowsCovers);
    if (older)
        lg->h.seeds = (uint16_t)(lg->h.seeds | kKnowsCovers | bit(LogKind::Cover));
    bool fresh = rehead || roll || renew, fits = had && mg == Got::Ok && !rewrite && more_fits(mo, *lg);
    bool on = fits && !fresh, join = had && mg == Got::Ok && !fits;
    bool moved = join && (rehead || mo.card != lg->h.card ||
                          (!mo.rows.empty() && mo.rows.front().pos <= lg->h.inherit_pos));
    bool deep = had && t == Got::Ok && ((fits && fresh) || (lg->tsize > kTailKept && (rewrite || fresh)));
    if (fits && fresh)
        more_take(*lg, mo);
    uint64_t seen_at = known && !fresh ? sn.rpos : 0;
    if ((!had || fresh) && !ident_.epoch(ep)) {
        retry(s);
        return;
    }
    mode_t m = s->mode();
    ::unlink((s->files + "base.tmp").c_str());
    errno = 0;
    bool wrote = true;
    if (!had) {
        if (over && !aside(s->files, "head", ep).empty())
            fsync_dir(dir_of(s->files + "head"));
        std::string kept = aside(s->files, "base", ep), kept_tail = aside(s->files, "tail", ep);
        aside(s->files, "more", ep);
        if (h != Got::None || !kept.empty() || !kept_tail.empty()) {
            ::unlink((s->files + "idx").c_str());
            fprintf(stderr, "funeos: chglog: %s %s%s%s%s%s, a new log\n", s->files.c_str(),
                    over ? "starts over" : "does not check", kept.empty() ? "" : ", kept as ", kept.c_str(),
                    kept_tail.empty() ? "" : kept.empty() ? ", kept as " : " and ", kept_tail.c_str());
        }
        wrote = log_create(*s, *lg, ep);
        if (wrote)
            log_event("funeos: chglog: a new log in %s\n", s->files.c_str());
    } else {
        if (mg == Got::Bad) {
            cut = true;
            fprintf(stderr, "funeos: chglog: %smore does not check, kept as %s\n", s->files.c_str(),
                    aside(s->files, "more", lg->h.epoch).c_str());
        }
        if (rehead) {
            log_event("funeos: chglog: %s named card %016llx, now %016llx, a new epoch\n", s->files.c_str(),
                      (unsigned long long)lg->h.card, (unsigned long long)s->id);
            lg->h.card = s->id;
            lg->h.inherit = s->kinds();
            lg->h.inherit_pos = lg->h.pos;
        } else if (roll) {
            log_event("funeos: chglog: %s is behind this unit's last read, a new epoch\n", s->files.c_str());
        }
        if (renew) {
            std::string kept = t == Got::Bad ? aside(s->files, "tail", ep) : "";
            fprintf(stderr, "funeos: chglog: %stail is missing or does not check%s%s, a new epoch\n",
                    s->files.c_str(), kept.empty() ? "" : ", kept as ", kept.c_str());
        }
        if (fresh) {
            lg->h.epoch = ep;
            rewrite = true;
        }
        if (fresh || older) {
            std::vector<uint8_t> hb = head_bytes(lg->h);
            if (!write_atomic(s->files + "head", hb.data(), hb.size(), "", m)) {
                int e = errno;
                if (e == EROFS)
                    retry(s);
                else
                    refuse(s, s->files + "head", e, true);
                return;
            }
        }
        wrote = (idx_ok(s->files + "idx", *lg->base, lg->bfd->fd, lg->ifd) ||
                 idx_make(s->files + "idx", *lg->base, lg->bfd->fd, m, lg->ifd)) &&
                (deep || (rewrite ? tail_put(s->files, *lg, m, join) : tail_open(s->files + "tail", *lg)));
        lg->vpos = lg->h.pos;
        lg->vhwm = lg->h.hwm;
        if (wrote && on) {
            more_take(*lg, mo);
            wrote = (lg->tfd.more = fd_open(s->files + "more", O_RDWR | O_APPEND)) != nullptr;
        }
    }
    if (!wrote) {
        int e = errno;
        if (e == EROFS)
            retry(s);
        else
            refuse(s, s->files, e, false);
        return;
    }
    if (!ident_.see(Stamp{std::max({lg->h.hwm, pd.hwm, mo.hwm}), 0})) {
        retry(s);
        return;
    }
    size_t merged = 0, back = 0;
    Pend left;
    left.card = s->id;
    left.epoch = pd.epoch;
    left.pos = pd.pos;
    left.hwm = pd.hwm;
    uint64_t hi = ident_.hlc();
    auto put = [&](const std::vector<uint8_t>& r, bool later) {
        Rec x;
        LogRec cur;
        if (!rec_parse(r.data(), r.size(), x))
            return 0;
        int got = base_find(*lg->base, lg->bfd->fd, x.kind, x.key, cur);
        auto it = lg->at.find({x.kind, x.key});
        std::vector<uint8_t> rec;
        if (it != lg->at.end()) {
            got = tail_bytes(lg->tail[it->second], lg->tfd, rec) ? 1 : -1;
            if (got > 0)
                rec_out(rec.data(), rec.size(), cur);
        }
        if (got < 0)
            return -1;
        bool flip = got && (later || x.pos > cur.pos) && !cur.tomb && cur.hlc == x.hlc && cur.origin == x.origin &&
                    cur.here != (x.here != 0);
        if (got && !above(x.hlc, x.origin, cur.hlc, cur.origin) && !flip)
            return 0;
        log_append(*lg, hi, r.data() + 9, r.size() - kRecHead, x.here);
        return 1;
    };
    bool tight = false;
    auto put_down = [&](bool ok) {
        if (ok)
            return true;
        int e = errno;
        tight = e == ENOSPC && !fresh && tail_open(s->files + "tail", *lg);
        if (!tight)
            refuse(s, s->files, e, false);
        return tight;
    };
    if (join) {
        const TailFds from{nullptr, mo.fd};
        std::map<KindKey, size_t> last;
        std::vector<uint8_t> rec;
        for (size_t i = 0; i < mo.rows.size(); i++)
            last[{mo.rows[i].kind, mo.rows[i].key}] = i;
        for (size_t i = 0; i < mo.rows.size(); i++) {
            const TailRow& r = mo.rows[i];
            if (last[{r.kind, r.key}] != i)
                continue;
            int n = tail_bytes(r, from, rec) ? put(rec, false) : -1;
            if (n < 0) {
                refuse(s, s->files + "more", errno, false);
                return;
            }
            back += n > 0;
        }
        if (moved && lg->h.inherit)
            lg->h.inherit_pos = lg->h.pos;
        log_event("funeos: chglog: %smore does not go on the tail, %zu of its %zu entries put behind it\n",
                  s->files.c_str(), back, mo.rows.size());
        if (!deep) {
            std::vector<uint8_t> hb = head_bytes(lg->h);
            if (!put_down(more_new(s->files, *lg, m) && write_atomic(s->files + "head", hb.data(), hb.size(), "", m)))
                return;
        }
    }
    if (deep && !put_down(deep_put(s->files, *lg, m)))
        return;
    if (!tight && (join || deep)) {
        lg->vpos = lg->h.pos;
        lg->vhwm = lg->h.hwm;
    }
    lg->owes_more = tight;
    lg->dpos = tight ? lg->vpos : lg->h.pos;
    for (size_t i = 0; i < pd.recs.size(); i++) {
        int n = lg->bytes < kLogTailHard && !tight ? put(pd.recs[i], true) : -1;
        merged += n > 0;
        if (n < 0) {
            left.recs.push_back(pd.recs[i]);
            left.here_only.push_back(pd.here_only[i]);
            left.bytes += 1 + pd.recs[i].size();
        }
    }
    bool due = lg->msize != 0 || tight;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (s->gone)
            return;
        if (over)
            s->renew();
        if (parked(*s)) {
            lg->bfd.reset();
            lg->ifd.reset();
            lg->tfd.reset();
            s->closed = true;
        }
        s->dev = dev;
        s->ro = false;
        s->log = std::move(lg);
        s->state = tight ? LogState::Full : LogState::Ok;
        s->compact_due = pd.epoch != 0 || due;
        s->unfit = pd;
        s->seen_pos = seen_at;
        if (!s->unit && (roll || renew || cut || (met && !known)))
            s->doubt();
        if (refused_id_[s->area] == s->id)
            refused_[s->area] = 0;
    }
    lost_put(s);
    if (clashed)
        ident_.clash();
    if (!s->unit) {
        opened_++;
        if (log_ready)
            log_ready();
        std::lock_guard<std::mutex> l(mu_);
        kick();
    } else if (unit_ready && persist_) {
        persist_->call(unit_ready);
    }
    if (!pd.epoch) {
        if (due)
            compact(s);
        seen(s);
        return;
    }
    if (!flush(s))
        return;
    {
        std::lock_guard<std::mutex> l(mu_);
        s->unfit = left.recs.empty() ? Pend{} : left;
    }
    compact(s);
    if (left.recs.empty()) {
        if (::unlink(s->pend_path().c_str()) == 0)
            fsync_dir(s->dir);
    } else {
        std::vector<uint8_t> pb = pend_bytes(left);
        errno = 0;
        if (!write_atomic(s->pend_path(), pb.data(), pb.size(), "", board::kDataMode))
            fprintf(stderr, "funeos: chglog: %s not written: %s\n", s->pend_path().c_str(),
                    strerror(errno ? errno : EIO));
    }
    log_event("funeos: chglog: %zu of %zu pending entries went into %s, %zu stay pending\n", merged, pd.recs.size(),
              s->files.c_str(), left.recs.size());
}

void ChgLog::reopen_job(const ScopeRef& s)
{
    std::shared_ptr<Base> b;
    Head h;
    uint64_t size = 0, msize = 0;
    bool ro = false;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (s->gone || !s->log || !s->log->base || !s->closed || hold_)
            return;
        b = s->log->base;
        h = s->log->h;
        size = s->log->tsize;
        msize = s->log->msize;
        ro = s->ro;
        enter(*s);
    }
    FdRef bfd, ifd;
    TailFds tfd;
    dev_t dev = dev_of(s->root);
    bool ok = base_same(s->files + "base", *b, bfd) &&
              (b->rows.size() == b->count() || idx_ok(s->files + "idx", *b, -1, ifd)) &&
              tail_same(s->files + "tail", h, size, ro, tfd.tail) &&
              more_same(s->files + "more", h, msize, ro, tfd.more);
    {
        std::lock_guard<std::mutex> l(mu_);
        if (!s->gone && s->log && s->log->base == b && !hold_) {
            if (ok) {
                s->log->bfd = std::move(bfd);
                s->log->ifd = std::move(ifd);
                s->log->tfd = std::move(tfd);
                s->closed = false;
                s->dev = dev;
                if (s->log->written < s->log->tail.size() || s->compact_due)
                    schedule(s);
            } else {
                s->state = LogState::NotReady;
                s->lose();
                fprintf(stderr, "funeos: chglog: %s changed while the card was held, no log until the next mount\n",
                        s->files.c_str());
            }
        } else if (!s->gone && hold_) {
            s->reopen = true;
        }
    }
    bfd.reset();
    ifd.reset();
    tfd.reset();
    if (ok && !ro)
        ::unlink((s->files + "base.tmp").c_str());
    bool head = ok && s->head_due.load();
    {
        std::lock_guard<std::mutex> l(mu_);
        leave(*s);
    }
    lost_put(s);
    if (head)
        head_job(s);
}

void ChgLog::schedule(const ScopeRef& s)
{
    if (!persist_ || s->queued.exchange(true))
        return;
    job(s, s->ro ? s->pend_path() : s->files + "tail", [this, s] { flush(s); }, [s] { s->queued = false; });
}

void ChgLog::job(const ScopeRef& s, const std::string& path, std::function<void()> fn, std::function<void()> failed)
{
    persist_->call(path, std::move(fn), std::move(failed), false);
}

bool ChgLog::flush(const ScopeRef& s)
{
    std::vector<TailRow> batch;
    std::vector<uint8_t> pb;
    TailFds fd;
    Head hd;
    size_t from = 0;
    bool owed = false, keep = false;
    uint64_t size = 0, msize = 0, join = 0;
    mode_t mode = s->mode();
    {
        std::lock_guard<std::mutex> l(mu_);
        s->queued = false;
        if (s->gone)
            return false;
        if (s->ro) {
            if (!s->pend.dirty)
                return true;
            pb = pend_bytes(s->pend);
            s->pend.dirty = false;
        } else {
            if (!s->log || s->state == LogState::NotReady || !s->log->tfd || parked(*s))
                return false;
            from = s->log->written;
            batch.assign(s->log->tail.begin() + (ptrdiff_t)from, s->log->tail.end());
            fd = s->log->tfd;
            size = s->log->tsize;
            msize = s->log->msize;
            hd = s->log->h;
            owed = s->head_due.load();
            keep = s->log->owes_more;
            join = from ? s->log->tail[from - 1].pos : s->log->base ? s->log->base->pos : 0;
            enter(*s);
        }
    }
    if (!pb.empty()) {
        errno = 0;
        if (mkdirs(s->dir, dir_mode(board::kDataMode)) &&
            write_atomic(s->pend_path(), pb.data(), pb.size(), "", board::kDataMode))
            return true;
        int e = errno;
        std::lock_guard<std::mutex> l(mu_);
        s->pend.dirty = true;
        if (!s->said)
            fprintf(stderr, "funeos: chglog: %s not written: %s\n", s->pend_path().c_str(), strerror(e ? e : EIO));
        s->said = true;
        return false;
    }
    int err = 0;
    uint64_t n = 0, more = msize;
    size_t split = 0;
    auto put = [&](const FdRef& to, uint64_t at, uint64_t& len, size_t a, size_t b) {
        for (size_t i = a; !err && i < b; i++) {
            TailRow& r = batch[i];
            if (!write_all(to->fd, r.raw.data(), r.raw.size()))
                err = errno ? errno : EIO;
            r.at = (uint32_t)(at + len);
            len += r.raw.size();
        }
        if (!err && a < b && fsync(to->fd) != 0)
            err = errno ? errno : EIO;
    };
    for (uint64_t end = size; !msize && !keep && split < batch.size() && (end += batch[split].len) <= kTailKept;)
        split++;
    put(fd.tail, size, n, 0, split);
    if (!err && split < batch.size()) {
        if (msize) {
            uint64_t len = 0;
            put(fd.more, msize, len, split, batch.size());
            more = msize + len;
        } else {
            std::vector<uint32_t> at;
            size_t k = split;
            if (split)
                join = batch[split - 1].pos;
            if (!rows_write(s->files + "more", more_head(hd, join, size + n), batch, k, UINT64_MAX, fd, mode, at, more) ||
                !(fd.more = fd_open(s->files + "more", O_RDWR | O_APPEND)))
                err = errno ? errno : EIO;
            for (size_t i = 0; !err && i < at.size(); i++)
                batch[split + i].at = at[i];
        }
    }
    bool torn = err && err != EROFS && ftruncate(fd.tail->fd, (off_t)size) != 0;
    if (err && err != EROFS && split < batch.size())
        torn = (msize ? ftruncate(fd.more->fd, (off_t)msize) != 0 : !keep && !more_gone(s->files + "more")) || torn;
    if (torn)
        fprintf(stderr, "funeos: chglog: %stail not cut: %s\n", s->files.c_str(), strerror(errno));
    FdRef made = msize ? nullptr : fd.more;
    fd.reset();
    bool ahead = false;
    if (!err && (owed || split < batch.size())) {
        std::vector<uint8_t> hb = head_bytes(hd);
        ahead = write_atomic(s->files + "head", hb.data(), hb.size(), "", mode);
        s->head_due = !ahead;
        if (!ahead)
            fprintf(stderr, "funeos: chglog: %shead not written: %s\n", s->files.c_str(), strerror(errno));
    }
    bool big = false;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (made && s->log && s->log->tfd)
            s->log->tfd.more = std::move(made);
        made.reset();
        leave(*s);
        if (s->gone || !s->log)
            return false;
        if (err) {
            if (keep && err == ENOSPC && !torn)
                s->state = LogState::Full;
            else
                failed(s, err);
            if (torn)
                s->state = LogState::NotReady;
        } else {
            Log& lg = *s->log;
            lg.written = from + batch.size();
            lg.tsize += n;
            lg.msize = more;
            lg.owes_more = lg.owes_more && !more;
            if (ahead) {
                lg.vpos = std::max(lg.vpos, hd.pos);
                lg.vhwm = std::max(lg.vhwm, hd.hwm);
            }
            for (size_t i = 0; i < batch.size(); i++) {
                TailRow& r = lg.tail[from + i];
                lg.dpos = std::max(lg.dpos, r.pos);
                if (i < split) {
                    lg.vpos = std::max(lg.vpos, r.pos);
                    lg.vhwm = std::max(lg.vhwm, take<uint64_t>(batch[i].raw.data() + 17));
                }
                r.at = batch[i].at;
                r.more = i >= split;
                std::vector<uint8_t>().swap(r.raw);
            }
            big = lg.bytes >= kLogTailMax || s->state == LogState::Full || s->compact_due;
        }
    }
    if (err) {
        lost_put(s);
        return false;
    }
    if (big)
        compact(s);
    seen(s);
    return true;
}

bool ChgLog::to_pend(const ScopeRef& s)
{
    if (s->unit || !s->log)
        return false;
    if (!s->pend.epoch && s->unfit.epoch)
        s->pend = std::move(s->unfit);
    if (!s->pend.epoch && !ident_.epoch(s->pend.epoch))
        return false;
    Log& lg = *s->log;
    std::vector<TailRow> left(lg.tail.begin() + (ptrdiff_t)lg.written, lg.tail.end());
    lg.tail.resize(lg.written);
    retail(lg);
    s->ro = true;
    s->state = LogState::Pending;
    s->pend.card = s->id;
    std::map<KindKey, Stamp> kept;
    for (const auto& r : s->pend.recs)
        kept[key_of(r)] = {take<uint64_t>(r.data() + 17), take<uint64_t>(r.data() + 25)};
    for (const TailRow& row : left) {
        const std::vector<uint8_t>& r = row.raw;
        auto it = kept.find(key_of(r));
        if (it == kept.end() || !above(it->second.hlc, it->second.origin, take<uint64_t>(r.data() + 17),
                                       take<uint64_t>(r.data() + 25)))
            pend_put(s, r.data() + 9, r.size() - kRecHead, r[8], false);
    }
    fprintf(stderr, "funeos: chglog: %s went read only, %zu entries kept in %s\n", s->root.c_str(), left.size(),
            s->pend_path().c_str());
    return true;
}

void ChgLog::failed(const ScopeRef& s, int err)
{
    if (err == EROFS && to_pend(s))
        return;
    Log& lg = *s->log;
    size_t left = lg.tail.size() - lg.written;
    s->lose();
    lg.tail.resize(lg.written);
    retail(lg);
    s->state = err == ENOSPC ? LogState::Full : LogState::NotReady;
    fprintf(stderr, "funeos: chglog: %stail not written: %s, %zu entries left to the next find\n", s->files.c_str(),
            strerror(err), left);
}

void ChgLog::seen(const ScopeRef& s)
{
    Seen sn;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (s->unit || s->gone || !s->log)
            return;
        sn = Seen{s->log->h.card, s->log->h.epoch, s->log->vpos, s->log->vhwm, std::min(s->seen_pos, s->log->dpos)};
    }
    std::vector<uint8_t> b = seen_bytes(sn);
    std::string path = s->dir + "/" + kLogSeen;
    errno = 0;
    if (!mkdirs(s->dir, dir_mode(board::kDataMode)) ||
        !write_atomic(path, b.data(), b.size(), "", board::kDataMode))
        fprintf(stderr, "funeos: chglog: %s not written: %s\n", path.c_str(), strerror(errno ? errno : EIO));
}

void ChgLog::compact(const ScopeRef& s)
{
    std::shared_ptr<ChgRewrite> run;
    std::shared_ptr<Base> base;
    std::vector<TailRow> rows;
    Head head;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (s->run && s->run->lost)
            s->run.reset();
        if (s->gone || s->ro || !s->log || !s->log->base || !s->log->bfd || parked(*s) ||
            (s->log->capped && s->log->written <= s->log->capped_n))
            return;
        if (!s->unit && audible_)
            return;
        if (s->run || (!s->log->written && s->state != LogState::Full && !s->compact_due))
            return;
        const Log& lg = *s->log;
        rows.assign(lg.tail.begin(), lg.tail.begin() + (ptrdiff_t)lg.written);
        base = lg.base;
        head = lg.h;
    }
    run = std::make_shared<ChgRewrite>(*s, base, std::move(rows), head);
    {
        std::lock_guard<std::mutex> l(mu_);
        if (s->gone || !s->log || s->log->base != base)
            return;
        s->run = run;
    }
    next(s, run);
}

void ChgLog::next(const ScopeRef& s, const std::shared_ptr<ChgRewrite>& run)
{
    job(s, s->files + "base", [this, s, run] { compact_job(s, run); }, [run] { run->lost = true; });
}

void ChgLog::compact_job(const ScopeRef& s, const std::shared_ptr<ChgRewrite>& run)
{
    const std::atomic<bool>& stop = stop_of(*s);
    bool quit = persist_->ending(), files = run->phase == ChgRewrite::Phase::Files, gone;
    const char* why = nullptr;
    FdRef bfd;
    TailFds tfd;
    Head now;
    bool keep = false;
    std::vector<TailRow> after;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (s->run != run)
            return;
        gone = s->gone;
        if (quit)
            why = "the player ends";
        else if (gone || stop.load())
            why = "the card is let go";
        else if (s->ro || s->state == LogState::NotReady || !s->log || !s->log->bfd || !s->log->tfd)
            why = "the log takes no entries";
        else if (s->log->base != run->old || s->log->h.epoch != run->hd.epoch || s->log->written < run->tl.size())
            why = "another log";
        else if (!run->same_rule(s->log->h))
            why = "a new unit id";
        if (!why) {
            bfd = s->log->bfd;
            tfd = s->log->tfd;
            now = s->log->h;
            keep = s->log->owes_more;
            if (files)
                after.assign(s->log->tail.begin() + (ptrdiff_t)run->tl.size(),
                             s->log->tail.begin() + (ptrdiff_t)s->log->written);
        }
        enter(*s);
    }
    ChgBuilt nb;
    int e = 0;
    ChgDone r = why ? ChgDone::Stop : files ? run->finish(now, after, tfd, keep, stop, nb, e)
                             : run->step(bfd->fd, tfd, stop, e);
    bfd.reset();
    tfd.reset();
    if (r != ChgDone::More) {
        run->out.shut();
        if (r != ChgDone::Ok && run->made && !gone && !stop.load())
            ::unlink(run->out.tmp().c_str());
    }
    bool more = false;
    {
        std::lock_guard<std::mutex> l(mu_);
        bool here = !s->gone && s->log && s->log->base == run->old, mine = s->run == run;
        if (r == ChgDone::Lost && here && !s->log->redone) {
            s->log->redone = true;
            why = "its file is not as left";
            r = ChgDone::Stop;
        }
        more = r == ChgDone::More && mine;
        if (more && run->opened)
            run->keep = run->opened;
        run->opened.reset();
        if (!more) {
            run->keep.reset();
            if (mine)
                s->run.reset();
            if (r == ChgDone::Ok && here)
                compacted(s, *run, nb, after.size());
            else if ((r == ChgDone::Stop || r == ChgDone::More) && !s->gone && !s->ro)
                again(s, *run, !mine ? nullptr : why ? why : "the card is let go", !quit && !stop.load());
            else if (r != ChgDone::Ok && r != ChgDone::Stop && r != ChgDone::More && here)
                spoiled(s, *run, r, nb, e);
            kick();
        }
        nb.bfd.reset();
        nb.ifd.reset();
        nb.tfd.reset();
        leave(*s);
    }
    lost_put(s);
    if (more)
        next(s, run);
}

void ChgLog::again(const ScopeRef& s, const ChgRewrite& run, const char* why, bool now)
{
    s->compact_due = true;
    if (why)
        log_event("funeos: chglog: %s not written new, %s, stopped after %u steps\n", s->files.c_str(), why,
                  run.steps.load());
    if (now && s->log && s->log->bfd && s->state != LogState::NotReady)
        schedule(s);
}

void ChgLog::spoiled(const ScopeRef& s, const ChgRewrite& run, ChgDone r, ChgBuilt& nb, int err)
{
    if (r == ChgDone::Room) {
        if (s->state == LogState::Ok)
            s->state = LogState::Full;
        if (!s->said)
            fprintf(stderr, "funeos: chglog: %s has no room to compact, card log full\n", s->files.c_str());
        s->said = true;
        return;
    }
    if (r == ChgDone::Cap) {
        if (s->state == LogState::Ok)
            s->state = LogState::Full;
        if (!s->log->capped)
            fprintf(stderr, "funeos: chglog: %s would pass %u entries or %llu MiB compacted, full but for removals\n",
                    s->files.c_str(), (unsigned)kRecMax, (unsigned long long)(kBaseMax >> 20));
        s->log->capped = true;
        s->log->capped_n = run.tl.size();
        return;
    }
    if (!nb.tail && err == EROFS && to_pend(s))
        return;
    s->state = !nb.tail && err == ENOSPC ? LogState::Full : LogState::NotReady;
    if (s->state == LogState::NotReady)
        s->lose();
    fprintf(stderr, "funeos: chglog: %s not compacted: %s\n", s->files.c_str(), strerror(err ? err : EIO));
}

void ChgLog::compacted(const ScopeRef& s, ChgRewrite& run, ChgBuilt& nb, size_t after)
{
    Log& lg = *s->log;
    lg.base = nb.base;
    if (parked(*s)) {
        lg.bfd.reset();
        lg.ifd.reset();
        lg.tfd.reset();
        s->closed = true;
    } else {
        lg.bfd = std::move(nb.bfd);
        lg.ifd = std::move(nb.ifd);
        lg.tfd = std::move(nb.tfd);
    }
    lg.tail.erase(lg.tail.begin(), lg.tail.begin() + (ptrdiff_t)run.tl.size());
    lg.written -= run.tl.size();
    for (size_t i = 0; i < nb.at.size(); i++)
        lg.tail[i].at = nb.at[i];
    for (size_t i = 0; i < nb.at.size(); i++)
        lg.tail[i].more = i >= nb.split;
    retail(lg);
    lg.h.floor = nb.h.floor;
    lg.h.drops = nb.h.drops;
    if (run.hd.rfrom && run.same_rule(lg.h))
        lg.h.rfrom = lg.h.rto = lg.h.rlow = 0;
    lg.dpos = std::max(lg.dpos, nb.base->pos);
    lg.vpos = std::max(lg.vpos, nb.h.pos);
    lg.vhwm = std::max(lg.vhwm, nb.h.hwm);
    lg.tsize = nb.tsize;
    lg.msize = nb.msize;
    s->compact_due = lg.h.rfrom != 0;
    s->head_due = false;
    if (s->state == LogState::Full)
        s->state = LogState::Ok;
    if (s->unit && (s->dropped || s->owes) && unit_ready) {
        s->dropped = false;
        s->owes = 0;
        s->lost.clear();
        persist_->call(unit_ready);
    } else if (!s->unit && s->owes) {
        opened_++;
        if (log_ready)
            persist_->call(log_ready);
    }
    s->said = false;
    lg.capped = lg.redone = false;
    log_event("funeos: chglog: %s written new, %zu entries, %llu bytes, %zu came meanwhile, %u steps in %lld ms\n",
              s->files.c_str(), nb.base->count(), (unsigned long long)nb.base->size, after, run.steps + 1,
              (long long)(clock_ms(CLOCK_MONOTONIC) - run.from));
}

void ChgLog::head_job(const ScopeRef& s)
{
    std::vector<uint8_t> hb;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (s->gone || s->ro || !s->log)
            return;
        if (parked(*s) || s->closed) {
            s->head_due = true;
            return;
        }
        hb = head_bytes(s->log->h);
        s->head_due = false;
        enter(*s);
    }
    bool ok = write_atomic(s->files + "head", hb.data(), hb.size(), "", s->mode());
    int e = errno;
    std::lock_guard<std::mutex> l(mu_);
    leave(*s);
    if (!ok) {
        s->head_due = true;
        fprintf(stderr, "funeos: chglog: %shead not written: %s\n", s->files.c_str(), strerror(e));
    }
}

int ChgLog::fetch(std::unique_lock<std::mutex>& l, const ScopeRef& s, uint8_t kind, uint64_t key, LogRec& out)
{
    for (int tries = 0; tries < kTries; tries++) {
        if (s->gone || s->state == LogState::NotReady)
            return -1;
        if (s->ro)
            for (const auto& r : s->pend.recs)
                if (key_of(r) == KindKey{kind, key}) {
                    rec_out(r.data(), r.size(), out);
                    return 1;
                }
        if (!s->log)
            return 0;
        Log* lg = s->log.get();
        auto it = lg->at.find({kind, key});
        if (it != lg->at.end()) {
            TailRow row = lg->tail[it->second];
            TailFds from = lg->tfd;
            std::vector<uint8_t> rec;
            if (row.raw.empty() && !from)
                return -1;
            if (row.raw.empty()) {
                enter(*s);
                l.unlock();
                bool read = tail_bytes(row, from, rec);
                from.reset();
                l.lock();
                leave(*s);
                if (s->gone || s->log.get() != lg)
                    continue;
                it = lg->at.find({kind, key});
                if (it == lg->at.end() || lg->tail[it->second].pos != row.pos)
                    continue;
                if (!read)
                    return -1;
            }
            const std::vector<uint8_t>& got = row.raw.empty() ? rec : row.raw;
            rec_out(got.data(), got.size(), out);
            return 1;
        }
        std::shared_ptr<Base> b = lg->base;
        if (!b || (b->offs.empty() && !b->ntomb))
            return 0;
        FdRef fd = lg->bfd;
        if (!fd)
            return -1;
        enter(*s);
        l.unlock();
        LogRec r;
        int got = base_find(*b, fd->fd, kind, key, r);
        fd.reset();
        l.lock();
        leave(*s);
        if (s->gone || s->log.get() != lg || lg->base != b || lg->at.count({kind, key}))
            continue;
        if (got > 0)
            out = std::move(r);
        return got;
    }
    return -1;
}

LogPut ChgLog::pend_put(const ScopeRef& s, const uint8_t* e, size_t n, uint8_t on, bool here_only)
{
    Pend& pd = s->pend;
    if (!pd.epoch)
        return LogPut::NotReady;
    KindKey k{e[5], take<uint64_t>(e + 24)};
    size_t i = 0, need = n + kRecHead + 1;
    while (i < pd.recs.size() && key_of(pd.recs[i]) != k)
        i++;
    if (i < pd.recs.size()) {
        here_only = here_only && pd.here_only[i];
        pd.bytes -= 1 + pd.recs[i].size();
        pd.recs.erase(pd.recs.begin() + (ptrdiff_t)i);
        pd.here_only.erase(pd.here_only.begin() + (ptrdiff_t)i);
    }
    while (pd.recs.size() >= kLogPendMax || pd.bytes + need > kPendBytes) {
        size_t j = 0;
        while (j < pd.recs.size() && !pd.here_only[j])
            j++;
        if (j == pd.recs.size()) {
            s->state = LogState::Full;
            return LogPut::Full;
        }
        pd.bytes -= 1 + pd.recs[j].size();
        pd.recs.erase(pd.recs.begin() + (ptrdiff_t)j);
        pd.here_only.erase(pd.here_only.begin() + (ptrdiff_t)j);
    }
    uint64_t pos = std::max({ident_.hlc() + 1, pd.pos + 1, s->log ? s->log->h.pos + 1 : 0});
    pd.recs.push_back(rec_bytes(pos, on, e, n));
    pd.here_only.push_back(here_only ? 1 : 0);
    pd.pos = pos;
    pd.hwm = std::max(pd.hwm, take<uint64_t>(e + 8));
    pd.bytes += need;
    pd.dirty = true;
    s->state = LogState::Pending;
    schedule(s);
    return LogPut::Stored;
}

LogPut ChgLog::store(const ScopeRef& s, const uint8_t* e, size_t n, uint8_t on, bool here_only, bool held)
{
    if (s->ro)
        return pend_put(s, e, n, on, here_only);
    Log& lg = *s->log;
    bool cut = lg.capped && held && (!on || (e[6] & kLogGone));
    if ((s->state == LogState::Full && !cut) || lg.bytes >= kLogTailHard) {
        s->state = LogState::Full;
        s->owe(e[5]);
        schedule(s);
        return LogPut::Full;
    }
    log_append(lg, ident_.hlc(), e, n, on);
    schedule(s);
    return LogPut::Stored;
}

LogPut ChgLog::change(uint64_t card, LogKind kind, uint64_t key, const LogItem& item, const LogProv& prov)
{
    uint8_t k = (uint8_t)kind;
    uint64_t want = 0;
    if (k >= kLogKinds || item.name.size() > kLogNameMax || item.value.size() > kLogValueMax ||
        prov.source.size() > kLogMetaMax || prov.credit.size() > kLogMetaMax ||
        !log_key(kind, item.name, item.value, want) || want != key || has_kind(kUnitKinds, k) == (card != 0) ||
        (has_kind(kPathKinds, k) && !card_rel_ok(item.name)))
        return LogPut::Bad;
    if ((item.flags & kLogFound) && hooks_.held && hooks_.held(kind, key, item))
        return LogPut::Held;
    bool seed = item.flags & kLogSeed, gone = item.flags & kLogGone, found = item.flags & kLogFound;
    for (int tries = 0; tries < kTries; tries++) {
        LogEntry e;
        e.kind = kind;
        e.key = key;
        e.item = item;
        e.prov = prov;
        e.clock = kClockStep;
        Stamp st;
        if (!seed && !ident_.stamp(st, &e.clock))
            return LogPut::NotReady;
        if (!seed && !found && !e.prov.at)
            e.prov.at = ident_.now_ms();
        if (!seed && e.prov.by_kind == LogBy::Unit && !e.prov.by)
            e.prov.by = st.origin;
        std::unique_lock<std::mutex> l(mu_);
        ScopeRef s = scope(card, k);
        if (!s || s->gone || s->state == LogState::NotReady) {
            if (s)
                open(s);
            return LogPut::NotReady;
        }
        LogRec cur;
        bool row = kind == LogKind::PlRow && !gone;
        int got = seed || gone || row ? fetch(l, s, k, key, cur) : 0;
        if (got < 0 || s->gone)
            return LogPut::NotReady;
        if (row && got && !seed) {
            LogEntry was;
            const bool live = !cur.tomb && log_parse(cur.entry, was) && !(was.item.flags & kLogGone);
            if (live && !item.moved)
                e.item.moved = row_act(was);
            else if (!live && item.moved)
                e.item.moved = std::max(item.moved, (cur.tomb ? cur.hlc : row_act(was)) + 1);
        }
        if (seed) {
            if (s->ro)
                return LogPut::NotReady;
            if (got)
                return LogPut::Older;
            std::vector<uint8_t> b = log_bytes(e);
            return store(s, b.data(), b.size(), 1, false, false);
        }
        if (gone && found && got && !cur.tomb && s->log && has_kind(s->log->h.inherit, k) &&
            cur.pos <= s->log->h.inherit_pos)
            return cur.here ? store(s, cur.entry.data(), cur.entry.size(), 0, true, true) : LogPut::Stored;
        if (st.hlc > ident_.hlc())
            continue;
        uint64_t hi = top(*s);
        if (st.hlc <= hi) {
            l.unlock();
            if (!ident_.see(Stamp{hi, 0}))
                return LogPut::NotReady;
            continue;
        }
        e.hlc = st.hlc;
        e.origin = st.origin;
        if (kind == LogKind::PlRow && e.item.moved >= e.hlc)
            e.item.moved = 0;
        std::vector<uint8_t> b = log_bytes(e);
        return store(s, b.data(), b.size(), 1, false, gone && got > 0 && !cur.tomb);
    }
    return LogPut::NotReady;
}

LogPut ChgLog::apply(uint64_t card, const std::vector<uint8_t>& entry)
{
    LogEntry e;
    if (!log_parse(entry, e) || !ident_.plausible(e.hlc))
        return LogPut::Bad;
    uint8_t k = (uint8_t)e.kind;
    bool seed = e.item.flags & kLogSeed;
    if (seed ? (e.hlc || e.origin) : (!e.hlc || !e.origin))
        return LogPut::Bad;
    if (k < kLogKinds) {
        uint64_t want = 0;
        if (!log_key(e.kind, e.item.name, e.item.value, want) || want != e.key ||
            has_kind(kUnitKinds, k) != !card)
            return LogPut::Bad;
    }
    uint64_t me = ident_.unit();
    if (!seed && me && e.origin == me && e.hlc > ident_.ceiling()) {
        ident_.see(Stamp{e.hlc, 0});
        return LogPut::Bad;
    }
    if (!seed && !ident_.see(Stamp{e.hlc, e.origin}))
        return LogPut::NotReady;
    StampIn in = ident_.reading();
    bool reads = !seed && !(e.item.flags & kLogFound) && in.ms >= 0 &&
                 (in.clock == (uint8_t)ClockSource::Anchor || in.clock == (uint8_t)ClockSource::Sntp);
    LogPut r = LogPut::NotReady;
    {
        std::unique_lock<std::mutex> l(mu_);
        ScopeRef s = scope(card, k);
        if (!s || s->gone || s->state == LogState::NotReady) {
            if (s)
                open(s);
        } else if (!(seed && s->ro)) {
            LogRec cur;
            int got = fetch(l, s, k, e.key, cur);
            if (got == 0 || (got > 0 && !seed && above(e.hlc, e.origin, cur.hlc, cur.origin)))
                r = store(s, entry.data(), entry.size(), 1, false, got > 0 && !cur.tomb);
            else if (got > 0)
                r = LogPut::Older;
        }
        if (r == LogPut::Stored && reads) {
            bool far = e.prov.at > in.ms + NetClock::kClockAheadMs;
            auto it = std::find(ahead_.begin(), ahead_.end(), e.origin);
            if (far && it == ahead_.end()) {
                if (ahead_.size() >= kAheadMax)
                    ahead_.erase(ahead_.begin());
                ahead_.push_back(e.origin);
            } else if (!far && it != ahead_.end()) {
                ahead_.erase(it);
            }
        }
    }
    return r;
}

void ChgLog::here(uint64_t card, LogKind kind, uint64_t key, bool on)
{
    uint8_t k = (uint8_t)kind;
    std::unique_lock<std::mutex> l(mu_);
    ScopeRef s = scope(card, k);
    LogRec cur;
    if (!s || s->gone || s->state == LogState::NotReady || fetch(l, s, k, key, cur) <= 0 || cur.tomb ||
        cur.here == on)
        return;
    store(s, cur.entry.data(), cur.entry.size(), on ? 1 : 0, true, true);
}

bool ChgLog::find(uint64_t card, LogKind kind, uint64_t key, LogRec& out)
{
    std::unique_lock<std::mutex> l(mu_);
    ScopeRef s = scope(card, (uint8_t)kind);
    return s && fetch(l, s, (uint8_t)kind, key, out) > 0;
}

bool ChgLog::seeding(uint64_t card, LogKind kind)
{
    std::lock_guard<std::mutex> l(mu_);
    ScopeRef s = scope(card, (uint8_t)kind);
    return s && !s->gone && !s->ro && s->log && has_kind(s->log->h.seeds, (uint8_t)kind);
}

bool ChgLog::unread(uint64_t card, LogKind kind)
{
    std::lock_guard<std::mutex> l(mu_);
    ScopeRef s = scope(card, (uint8_t)kind);
    return s && !s->gone && s->log && has_kind((uint16_t)(s->log->h.seeds | s->log->h.inherit), (uint8_t)kind);
}

void ChgLog::skipped(uint64_t card, LogKind kind)
{
    std::lock_guard<std::mutex> l(mu_);
    if (ScopeRef s = scope(card, (uint8_t)kind))
        s->owes = (uint16_t)(s->owes & ~bit(kind));
}

bool ChgLog::shut(uint64_t card)
{
    std::lock_guard<std::mutex> l(mu_);
    ScopeRef s = scope(card, kLogKinds);
    return !s || s->gone || s->ro || s->state == LogState::NotReady;
}

bool ChgLog::wants_marks(uint64_t card)
{
    constexpr uint16_t kMarks = bit(LogKind::Pin) | bit(LogKind::Offset) | bit(LogKind::Book);
    std::lock_guard<std::mutex> l(mu_);
    ScopeRef s = scope(card, kLogKinds);
    return s && !s->gone && !s->ro && s->log && ((s->log->h.seeds | s->log->h.inherit | s->owes) & kMarks);
}

void ChgLog::walked(uint64_t card, LogKind kind)
{
    uint8_t k = (uint8_t)kind;
    std::lock_guard<std::mutex> l(mu_);
    ScopeRef s = k < kLogKinds ? scope(card, k) : ScopeRef();
    if (!s || s->gone || s->ro || !s->log || s->state == LogState::NotReady || !persist_)
        return;
    if (!s->unit && !s->looked && !has_kind(kWalkKinds, k))
        return;
    Head& h = s->log->h;
    uint16_t b = (uint16_t)(1u << k);
    s->owes = (uint16_t)(s->owes & ~b);
    if (!((h.seeds | h.inherit) & b))
        return;
    h.seeds = (uint16_t)(h.seeds & ~b);
    h.inherit = (uint16_t)(h.inherit & ~b);
    if (!h.inherit)
        h.inherit_pos = 0;
    job(s, s->files + "head", [this, s] { head_job(s); }, [s] { s->head_due = true; });
}

bool ChgLog::info(uint64_t card, LogInfo& out)
{
    std::lock_guard<std::mutex> l(mu_);
    ScopeRef s = scope(card, kLogKinds);
    if (!s || s->gone)
        return false;
    out = LogInfo{};
    out.card = s->id;
    out.parent = s->parent;
    out.state = s->state;
    out.pend_epoch = s->pend.epoch;
    out.pend_pos = s->pend.pos;
    if (s->log) {
        out.epoch = s->log->h.epoch;
        out.pos = s->log->dpos;
        out.floor = s->log->h.floor;
        out.drops = s->log->h.drops;
    } else {
        out.epoch = s->seed_epoch;
        out.read_seeds = s->ro && s->seed_epoch;
    }
    return true;
}

bool ChgLog::page(uint64_t card, uint64_t epoch, uint64_t after, size_t count, std::vector<LogRec>& out,
                  uint64_t& last, bool& more)
{
    out.clear();
    more = false;
    last = after;
    std::unique_lock<std::mutex> l(mu_);
    for (int tries = 0; tries < kTries; tries++) {
        ScopeRef s = scope(card, kLogKinds);
        if (!s || s->gone || !s->log || s->log->h.epoch != epoch || !s->log->base)
            return false;
        Log* lg = s->log.get();
        std::shared_ptr<Base> b = lg->base;
        FdRef bfd = lg->bfd, ifd = lg->ifd;
        TailFds tfd = lg->tfd;
        if (!bfd || !tfd || (!ifd && b->rows.size() != b->count()))
            return false;
        std::vector<TailRow> tail(lg->tail.begin(), lg->tail.begin() + (ptrdiff_t)lg->written);
        std::vector<bool> top(tail.size());
        const std::map<KindKey, size_t> at = lg->at;
        for (const auto& x : at)
            if (x.second < top.size())
                top[x.second] = true;
        ScopeRef held_scope = s;
        enter(*held_scope);
        l.unlock();
        std::vector<LogRec> got;
        uint64_t seen_pos = after;
        bool more_base = false;
        bool ok = base_page(*b, ifd ? ifd->fd : -1, bfd->fd, after, count, got, seen_pos, more_base);
        got.erase(std::remove_if(got.begin(), got.end(),
                                 [&](const LogRec& r) { return at.count({(uint8_t)r.kind, r.key}) != 0; }),
                  got.end());
        std::vector<uint8_t> rec;
        for (size_t i = 0; ok && !more_base && i < tail.size(); i++) {
            if (tail[i].pos <= after)
                continue;
            if (got.size() >= count) {
                more_base = true;
                break;
            }
            seen_pos = tail[i].pos;
            if (!top[i])
                continue;
            ok = tail_bytes(tail[i], tfd, rec);
            LogRec r;
            if (ok)
                rec_out(rec.data(), rec.size(), r);
            got.push_back(std::move(r));
        }
        bfd.reset();
        ifd.reset();
        tfd.reset();
        l.lock();
        leave(*held_scope);
        if (held_scope->gone || held_scope->log.get() != lg || lg->base != b)
            continue;
        if (!ok)
            return false;
        last = seen_pos;
        more = more_base;
        out = std::move(got);
        return true;
    }
    return false;
}

bool ChgLog::page_pend(uint64_t card, uint64_t epoch, uint64_t after, size_t count, std::vector<LogRec>& out,
                       bool& more)
{
    out.clear();
    more = false;
    std::lock_guard<std::mutex> l(mu_);
    if (!card_ || card_->gone || card_->id != card || !card_->pend.epoch)
        return false;
    if (epoch != card_->pend.epoch)
        after = 0;
    for (const auto& r : card_->pend.recs) {
        if (take<uint64_t>(r.data()) <= after)
            continue;
        if (out.size() >= count) {
            more = true;
            break;
        }
        LogRec x;
        rec_out(r.data(), r.size(), x);
        out.push_back(std::move(x));
    }
    return true;
}

bool ChgLog::ahead(uint64_t origin)
{
    std::lock_guard<std::mutex> l(mu_);
    return std::find(ahead_.begin(), ahead_.end(), origin) != ahead_.end();
}

void ChgLog::renewed(uint64_t old_id, uint64_t new_id)
{
    uint64_t low = 0;
    if (!hooks_.cursor || !hooks_.cursor(old_id, low))
        return;
    std::lock_guard<std::mutex> l(mu_);
    for (const ScopeRef& s : {card_, area_, unit_})
        if (s && !s->gone && persist_)
            job(s, s->ro ? s->pend_path() : s->files + "tail",
                [this, s, old_id, new_id, low] { reorigin(s, old_id, new_id, low); }, {});
}

void ChgLog::reorigin(const ScopeRef& s, uint64_t old_id, uint64_t new_id, uint64_t low)
{
    std::vector<KindKey> keys;
    std::shared_ptr<Base> b;
    std::vector<TailRow> tail;
    FdRef fd;
    TailFds tfd;
    auto pick = [&](const uint8_t* p) {
        if (take<uint64_t>(p + 25) == old_id && take<uint64_t>(p + 17) > low)
            keys.emplace_back(p[14], take<uint64_t>(p + 33));
    };
    {
        std::lock_guard<std::mutex> l(mu_);
        if (s->gone || parked(*s))
            return;
        for (const auto& r : s->pend.recs)
            pick(r.data());
        if (s->log) {
            tail = s->log->tail;
            tfd = s->log->tfd;
            b = s->log->base;
            fd = s->log->bfd;
            if (!s->ro && b && b->ntomb) {
                s->log->h.rfrom = old_id;
                s->log->h.rto = new_id;
                s->log->h.rlow = low;
                s->compact_due = true;
            }
        }
        enter(*s);
    }
    if (b && fd) {
        Window w(fd->fd, b->tombs_at);
        for (uint32_t o : b->offs)
            if (const uint8_t* p = w.at(o, 41))
                pick(p);
    }
    std::vector<uint8_t> rec;
    for (const TailRow& r : tail)
        if (tail_bytes(r, tfd, rec))
            pick(rec.data());
    fd.reset();
    tfd.reset();
    std::unique_lock<std::mutex> l(mu_);
    leave(*s);
    size_t n = 0;
    for (const KindKey& k : keys) {
        LogRec cur;
        if (fetch(l, s, k.first, k.second, cur) <= 0 || cur.tomb || cur.origin != old_id || cur.hlc <= low)
            continue;
        memcpy(cur.entry.data() + 16, &new_id, sizeof new_id);
        if (store(s, cur.entry.data(), cur.entry.size(), cur.here ? 1 : 0, false, false) == LogPut::Stored)
            n++;
    }
    if (s->compact_due && !s->gone && persist_) {
        job(s, s->files + "head", [this, s] { head_job(s); }, [s] { s->head_due = true; });
        schedule(s);
    }
    if (n)
        log_event("funeos: chglog: %zu entries of %016llx now carry %016llx\n", n, (unsigned long long)old_id,
                  (unsigned long long)new_id);
}

namespace {

constexpr size_t kListSlice = 8, kListBytesMax = 4u << 20;
constexpr size_t kNodeBytes = 2 * sizeof(void*);
constexpr uint8_t kTypeOther = 0, kTypeAudio = 1, kTypeSide = 2, kTypeArt = 3, kTypeLrc = 4, kTypeEpub = 5;

enum : int {
    kReStart,
    kReTable,
    kRePrev,
    kReNow,
    kReMoves,
    kRePaths,
    kReSweep,
    kReSideList,
    kReSide,
    kReArt,
    kReEpubs,
    kReDrop,
    kReListScan,
    kReRowScan,
    kReLists,
    kReListsGone,
    kReEnd
};

template <class F>
int each_kind(const Base& b, int fd, const std::vector<TailRow>& tail, const TailFds& tfd, uint8_t k, uint64_t after,
              bool first, const std::atomic<bool>& stop, F&& fn)
{
    auto skip = [&](uint8_t kind, uint64_t key) { return kind != k ? kind < k : !first && key <= after; };
    uint8_t h[41];
    size_t lo = 0, hi = b.offs.size();
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (!pread_all(fd, h, sizeof h, b.offs[mid]))
            return -1;
        if (skip(h[14], take<uint64_t>(h + 33)))
            lo = mid + 1;
        else
            hi = mid;
    }
    size_t ri = lo;
    lo = 0;
    hi = b.ntomb;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (!pread_all(fd, h, 17, b.tombs_at + (uint64_t)mid * kTomb))
            return -1;
        if (skip(h[8], take<uint64_t>(h + 9)))
            lo = mid + 1;
        else
            hi = mid;
    }
    size_t ti = lo, xi = 0, steps = 0;
    std::vector<uint8_t> rec;
    Window rw(fd, b.tombs_at), tw(fd, b.size);
    LogRec rr, tr;
    bool hr = false, ht = false;
    for (;;) {
        if (!(++steps & 255) && stop.load())
            return -1;
        if (!hr && ri < b.offs.size()) {
            const uint8_t* p = rw.at(b.offs[ri], kRecHead);
            if (!p)
                return -1;
            size_t n = kRecHead + take<uint32_t>(p + 9) + 4;
            Rec x;
            if (n > kRecHead + kLogEntryMax + 4 || !(p = rw.at(b.offs[ri], n)) || !rec_parse(p, n, x))
                return -1;
            if (x.kind != k) {
                ri = b.offs.size();
            } else {
                rec_out(p, n, rr);
                hr = true;
            }
        }
        if (!ht && ti < b.ntomb) {
            const uint8_t* p = tw.at(b.tombs_at + (uint64_t)ti * kTomb, kTomb);
            Tomb x;
            if (!p || !tomb_parse(p, x))
                return -1;
            if (x.kind != k) {
                ti = b.ntomb;
            } else {
                tomb_out(x, tr);
                ht = true;
            }
        }
        bool hx = xi < tail.size();
        if (!hr && !ht && !hx)
            return 0;
        uint64_t xk = hx ? tail[xi].key : 0, best = 0;
        bool any = false;
        auto pick = [&](bool has, uint64_t key) {
            if (has && (!any || key < best)) {
                best = key;
                any = true;
            }
        };
        pick(hr, rr.key);
        pick(ht, tr.key);
        pick(hx, xk);
        bool ok;
        if (hx && xk == best) {
            LogRec x;
            if (!tail_bytes(tail[xi], tfd, rec))
                return -1;
            rec_out(rec.data(), rec.size(), x);
            ok = fn(x);
            xi++;
        } else if (hr && rr.key == best) {
            ok = fn(rr);
        } else {
            ok = fn(tr);
        }
        if (hr && rr.key == best) {
            hr = false;
            ri++;
        }
        if (ht && tr.key == best) {
            ht = false;
            ti++;
        }
        if (!ok)
            return 1;
    }
}

bool ends_ci(const std::string& s, const char* tail)
{
    size_t n = strlen(tail);
    return s.size() > n && strcasecmp(s.c_str() + s.size() - n, tail) == 0;
}

std::string rel_dir(const std::string& path)
{
    size_t k = path.rfind('/');
    return k == std::string::npos ? "" : path.substr(0, k);
}

uint8_t file_type(const std::string& name)
{
    std::string b = base_of(name);
    if (format_of(b.c_str()) != Format::None)
        return kTypeAudio;
    if (lyric_ext(b) >= 0)
        return kTypeLrc;
    if (ends_ci(b, ".cue"))
        return kTypeSide;
    if (ends_ci(b, ".epub"))
        return kTypeEpub;
    return art_rank(b.c_str()) > 0 ? kTypeArt : kTypeOther;
}

}

bool log_file_ok(const std::string& rel) { return card_rel_ok(rel) && file_type(rel) != kTypeOther; }

bool log_side(const std::string& rel)
{
    uint8_t t = file_type(rel);
    return t == kTypeLrc || t == kTypeSide || t == kTypeArt;
}

bool log_same_type(const std::string& a, const std::string& b) { return file_type(a) == file_type(b); }

static size_t album_folder(const std::string& name)
{
    size_t at = name.find('\n');
    at = at == std::string::npos ? at : name.find("\n", at + 1);
    return at == std::string::npos || name.compare(at + 1, 1, "/") != 0 ? std::string::npos : at + 2;
}

std::string log_rel(const std::string& name)
{
    if (area_rel(name))
        return name.substr(kAreaPrefixLen);
    size_t at = album_folder(name);
    return at == std::string::npos || name.compare(at, kAreaPrefixLen, kAreaPrefix) != 0
               ? name
               : name.substr(0, at) + name.substr(at + kAreaPrefixLen);
}

std::string log_view(const std::string& name) { return kAreaPrefix + name; }

std::string log_view_album(const std::string& name)
{
    size_t at = album_folder(name);
    return at == std::string::npos ? name : name.substr(0, at) + kAreaPrefix + name.substr(at);
}

uint64_t album_log_key(const Snapshot& s, uint32_t album) { return hash64(log_rel(album_name(s, album))); }

std::string album_name(const Snapshot& s, uint32_t album)
{
    const LibAlbum& a = s.album(album);
    std::string n = std::string(s.str(a.title)) + '\n' + s.str(a.artist);
    if (a.scope)
        n += std::string("\n") + s.str(a.scope);
    return n;
}

uint64_t row_key(const std::string& list, const std::string& row, uint32_t n)
{
    return hash64(list + "\n" + row + "\n" + std::to_string(n));
}

uint64_t row_act(const LogEntry& e)
{
    return std::max<uint64_t>(e.item.moved && e.item.moved < e.hlc ? e.item.moved : e.hlc, 1);
}

std::string row_value(const std::string& row, uint32_t n, uint64_t anchor)
{
    std::vector<uint8_t> b;
    put_str(b, row);
    put_le(b, n);
    put_le(b, anchor);
    return std::string(b.begin(), b.end());
}

uint64_t ChgLog::card() const
{
    std::lock_guard<std::mutex> l(mu_);
    return card_ && !card_->gone && card_->usable ? card_->id : 0;
}

uint64_t ChgLog::card(const std::string& dir) const
{
    std::lock_guard<std::mutex> l(mu_);
    return card_ && !card_->gone && card_->usable && card_->dir == dir ? card_->id : 0;
}

uint64_t ChgLog::area() const
{
    std::lock_guard<std::mutex> l(mu_);
    return area_ && !area_->gone && area_->usable ? area_->id : 0;
}

bool ChgLog::findable(uint64_t card)
{
    std::lock_guard<std::mutex> l(mu_);
    ScopeRef s = card ? scope(card, kLogKinds) : ScopeRef();
    return s && !s->gone && !s->ro && s->log && s->state != LogState::NotReady && !parked(*s);
}

int ChgLog::lookup(uint64_t card, LogKind kind, uint64_t key, LogRec& out)
{
    std::unique_lock<std::mutex> l(mu_);
    ScopeRef s = scope(card, (uint8_t)kind);
    return s ? fetch(l, s, (uint8_t)kind, key, out) : -1;
}

int ChgLog::scan_from(uint64_t card, LogKind kind, uint64_t after, bool first,
                      const std::function<bool(const LogRec&)>& fn)
{
    uint8_t k = (uint8_t)kind;
    std::shared_ptr<Base> b;
    FdRef fd;
    TailFds tfd;
    std::vector<TailRow> tail;
    ScopeRef s;
    {
        std::lock_guard<std::mutex> l(mu_);
        s = scope(card, k);
        if (!s || s->gone || s->ro || !s->log || !s->log->base || !s->log->bfd ||
            s->state == LogState::NotReady || parked(*s))
            return -1;
        const Log& lg = *s->log;
        if (!lg.tfd)
            return -1;
        for (auto it = first ? lg.at.lower_bound({k, 0}) : lg.at.upper_bound({k, after});
             it != lg.at.end() && it->first.first == k; ++it)
            tail.push_back(lg.tail[it->second]);
        b = lg.base;
        fd = lg.bfd;
        tfd = lg.tfd;
        enter(*s);
    }
    int rc = each_kind(*b, fd->fd, tail, tfd, k, after, first, stop_of(*s), fn);
    fd.reset();
    tfd.reset();
    std::lock_guard<std::mutex> l(mu_);
    leave(*s);
    return rc;
}

bool ChgLog::scan(uint64_t card, LogKind kind, const std::function<bool(const LogRec&)>& fn)
{
    return scan_from(card, kind, 0, true, fn) == 0;
}

LogPut ChgLog::found(uint64_t card, LogKind kind, uint64_t key, const LogItem& item, const LogProv& prov,
                     const LogRec* have)
{
    LogRec cur;
    int got = 1;
    if (have)
        cur = *have;
    else
        got = lookup(card, kind, key, cur);
    if (got < 0)
        return LogPut::NotReady;
    bool present = !(item.flags & kLogGone);
    LogItem it = item;
    if (!got) {
        if (!present)
            return LogPut::Older;
        it.flags = seeding(card, kind) ? kLogSeed : kLogFound;
        if (it.flags == kLogFound)
            return change(card, kind, key, it, prov);
        LogProv seed = prov;
        seed.by_kind = LogBy::Unknown;
        seed.by = 0;
        return change(card, kind, key, it, seed);
    }
    LogEntry e;
    bool live = !cur.tomb && log_parse(cur.entry, e) && !(e.item.flags & kLogGone);
    if (present && live && e.item.size == item.size && (!e.item.crc || !item.crc || e.item.crc == item.crc) &&
        e.item.name == item.name && e.item.value == item.value && e.prov.source == prov.source &&
        e.prov.credit == prov.credit) {
        if (!cur.here)
            here(card, kind, key, true);
        return LogPut::Older;
    }
    if (!present && !live) {
        if (!cur.here && !cur.tomb)
            here(card, kind, key, true);
        return LogPut::Older;
    }
    if (!present && has_kind(kStoreKinds, (uint8_t)kind)) {
        if (cur.here)
            here(card, kind, key, false);
        return LogPut::Older;
    }
    if (!present) {
        it = LogItem{};
        it.name = e.item.name;
        it.value = e.item.value;
    }
    it.flags = (uint8_t)(kLogFound | (present ? 0 : kLogGone));
    return change(card, kind, key, it, prov);
}

bool ChgLog::rows(uint64_t card, const std::string& list, const std::vector<std::string>& was,
                  const std::vector<std::string>& now, const LogProv& prov, const LogRowsAs& as)
{
    struct Row {
        uint64_t key, anchor;
        uint32_t n;
    };
    auto keyed = [&list](const std::vector<std::string>& rows) {
        std::vector<Row> out;
        std::unordered_map<std::string_view, uint32_t> n;
        out.reserve(rows.size());
        uint64_t prev = 0;
        for (const std::string& r : rows) {
            uint32_t c = n[r]++;
            uint64_t k = row_key(list, r, c);
            out.push_back({k, prev, c});
            prev = k;
        }
        return out;
    };
    std::vector<Row> a = keyed(was), b = keyed(now);
    std::unordered_map<uint64_t, uint64_t> old;
    for (const Row& r : a)
        old[r.key] = r.anchor;
    std::unordered_set<uint64_t> kept;
    LogItem item;
    item.name = list;
    bool ok = true;
    ScopeRef s;
    {
        std::lock_guard<std::mutex> l(mu_);
        s = scope(card, (uint8_t)LogKind::PlRow);
        if (s)
            s->adding++;
    }
    size_t put = 0;
    bool own = persist_ && persist_->tid() == self_tid(), stop = false;
    auto note = [&](LogPut p) {
        stop = p == LogPut::Full || p == LogPut::NotReady ||
               (p == LogPut::Stored && own && ++put % kRowsFlush == 0 && !flush(s));
        ok = ok && !stop && (p == LogPut::Stored || p == LogPut::Older);
    };
    auto enter = [&](uint64_t key, LogRowAs how, LogEntry& e) {
        if (how != LogRowAs::Theirs) {
            item.moved = how == LogRowAs::Changed ? e.item.moved : 0;
            return note(change(card, LogKind::PlRow, key, item, prov));
        }
        e.key = key;
        note(apply(card, log_bytes(e)));
    };
    for (size_t i = 0; i < b.size() && !stop; i++) {
        const Row& r = b[i];
        kept.insert(r.key);
        auto it = old.find(r.key);
        bool still = it != old.end() && it->second == r.anchor;
        if (still && !as)
            continue;
        item.flags = 0;
        item.value = row_value(now[i], r.n, r.anchor);
        LogEntry e;
        LogRowAs how = as ? as(item, e) : LogRowAs::Mine;
        if (!still || how != LogRowAs::Mine)
            enter(r.key, how, e);
    }
    for (size_t i = 0; i < a.size() && !stop; i++) {
        const Row& r = a[i];
        if (kept.count(r.key))
            continue;
        item.flags = kLogGone;
        item.value = row_value(was[i], r.n, r.anchor);
        LogEntry e;
        enter(r.key, as ? as(item, e) : LogRowAs::Mine, e);
    }
    std::lock_guard<std::mutex> l(mu_);
    if (s)
        s->adding--;
    return ok;
}

void ChgLog::reconcile(const LogDiff& d)
{
    std::vector<Recon::Move> moves;
    if (d.before && d.now && !d.moves.empty()) {
        std::vector<uint64_t> olds, news;
        for (const auto& m : d.moves) {
            olds.push_back(m.first);
            news.push_back(m.second);
        }
        std::vector<uint32_t> ot = link_tracks(*d.before, olds), nt = link_tracks(*d.now, news);
        std::unordered_set<uint64_t> albums;
        for (uint32_t a = 0; a < d.now->albums(); a++)
            albums.insert(album_log_key(*d.now, a));
        PathRec op, np;
        for (size_t i = 0; i < ot.size(); i++) {
            if (ot[i] == kNone || nt[i] == kNone || !d.before->rel(ot[i], op) || !d.now->rel(nt[i], np) ||
                op.path == np.path)
                continue;
            Recon::Move m;
            m.from = op.path;
            m.to = np.path;
            m.from_sub = track_sub(d.before->track(ot[i]));
            m.to_sub = track_sub(d.now->track(nt[i]));
            m.size = np.size;
            m.mtime = np.mtime;
            uint32_t oa = d.before->track(ot[i]).album, na = d.now->track(nt[i]).album;
            if (oa < d.before->albums() && na < d.now->albums()) {
                m.from_album = album_log_key(*d.before, oa);
                m.to_album = albums.count(m.from_album) ? m.from_album : album_log_key(*d.now, na);
                m.album = log_rel(album_name(*d.now, na));
            }
            moves.push_back(std::move(m));
        }
    }
    std::lock_guard<std::mutex> l(mu_);
    ScopeRef s = scope(d.card, kLogKinds);
    if (!s || s->gone || s->unit)
        return;
    recon_late_[s->area].reset();
    std::shared_ptr<Recon>& next = recon_next_[s->area];
    if (!next) {
        next = std::make_shared<Recon>();
        next->d = d;
        next->d.moves.clear();
    } else {
        LogDiff& m = next->d;
        m.now = d.now;
        if (!d.walked.empty()) {
            m.side = d.side;
            m.walked = d.walked;
            if (m.side_lrc && !d.side_lrc)
                m.lrc_all = true;
            m.side_lrc = d.side_lrc;
            m.lrc_all = m.lrc_all || d.lrc_all;
            m.lrc_dirs.insert(m.lrc_dirs.end(), d.lrc_dirs.begin(), d.lrc_dirs.end());
        }
        m.playlists = d.playlists;
        m.status = d.status;
        m.read_only = d.read_only;
        if (d.partial) {
            m.not_read.insert(m.not_read.end(), d.not_read.begin(), d.not_read.end());
            std::sort(m.not_read.begin(), m.not_read.end());
            m.not_read.erase(std::unique(m.not_read.begin(), m.not_read.end()), m.not_read.end());
            m.faults = m.faults || d.faults;
        } else {
            m.not_read = d.not_read;
            m.faults = d.faults;
        }
        m.epubs = d.epubs;
        m.shelved = d.shelved;
        m.partial = m.partial && d.partial;
        m.tracks = d.tracks;
        m.hint = m.hint && d.hint ? d.hint : nullptr;
    }
    std::vector<Recon::Move>& all = next->moves;
    if (all.empty())
        all = std::move(moves);
    else
        join_moves(all, std::move(moves));
    if (persist_ && (d.before != d.now || !d.walked.empty()))
        persist_->call([this, s] { doubt_job(s); });
    if (s->state == LogState::Full)
        schedule(s);
    kick();
}

void ChgLog::doubt_job(const ScopeRef& s)
{
    moves_read(s);
    moves_put(s);
    std::string path = s->dir + "/" + kLogOwed;
    Owed o = Owed::get(path, s->id);
    if (o.pending)
        return;
    o.pending = true;
    o.put(path, s->id);
    std::lock_guard<std::mutex> l(mu_);
    s->own_doubt = true;
}

void ChgLog::moves_read(const ScopeRef& s)
{
    if (s->moves_in)
        return;
    s->moves_in = true;
    std::vector<uint8_t> b;
    struct stat st;
    const std::string path = s->dir + "/" + kLogMoves;
    s->moves_out = stat(path.c_str(), &st) == 0 && st.st_size > (off_t)kMovesMax;
    if (s->moves_out || !read_file(path, b, kMovesMax))
        return;
    s->moves_out = true;
    s->moves = moves_of(b, s->id);
}

void ChgLog::moves_put(const ScopeRef& s)
{
    std::vector<MoveRow> all = s->moves;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (s->gone)
            return;
        for (const std::shared_ptr<Recon>& r : {recon_[s->area], recon_next_[s->area]})
            if (r && r->d.card == s->id)
                join_moves(all, r->moves);
    }
    std::string path = s->dir + "/" + kLogMoves;
    errno = 0;
    bool ok = true;
    if (!all.empty()) {
        std::vector<uint8_t> b = moves_bytes(all, s->id);
        errno = EFBIG;
        ok = b.size() <= kMovesMax && write_atomic(path, b.data(), b.size(), "", board::kDataMode);
    } else if (s->moves_out) {
        ok = ::unlink(path.c_str()) == 0 || errno == ENOENT;
    }
    s->moves_out = !all.empty();
    if (!ok)
        fprintf(stderr, "funeos: chglog: %s not written: %s\n", path.c_str(), strerror(errno ? errno : EIO));
}

bool ChgLog::rewriting(const ChgScope& s) const { return s.run && !s.run->lost; }

void ChgLog::kick()
{
    if (!persist_ || persist_->ending())
        return;
    for (const ScopeRef& s : {card_, area_}) {
        if (!s || recon_queued_[s->area])
            continue;
        std::shared_ptr<Recon>& r = recon_[s->area];
        std::shared_ptr<Recon>& next = recon_next_[s->area];
        if (r && (r->s != s || s->gone || s->ro))
            r.reset();
        if (next && (s->gone || s->ro || next->d.card != s->id))
            next.reset();
        if (!r && next) {
            r = std::move(next);
            r->s = s;
        }
        if (!r || parked(*s) || audible_ || !s->log || s->state == LogState::NotReady || rewriting(*s) || r->waits ||
            (r->again && s->state != LogState::Ok && !s->log->capped))
            continue;
        std::atomic<bool>& queued = recon_queued_[s->area];
        queued = true;
        job(s, s->files + "tail", [this, r = r] { recon_job(r); }, [&queued] { queued = false; });
    }
}

bool ChgLog::inherits(uint64_t card, LogKind kind)
{
    std::lock_guard<std::mutex> l(mu_);
    ScopeRef s = scope(card, (uint8_t)kind);
    return s && !s->gone && !s->ro && s->log && has_kind(s->log->h.inherit, (uint8_t)kind);
}

void ChgLog::recon_job(const std::shared_ptr<Recon>& r)
{
    uint32_t swaps = swaps_;
    bool swap = swap_open && !r->phase && swap_open(r->d.card);
    {
        std::lock_guard<std::mutex> l(mu_);
        recon_queued_[r->s->area] = false;
        r->waits = swap && swaps_ == swaps;
        if (swap) {
            kick();
            return;
        }
        std::shared_ptr<Recon>& cur = recon_[r->s->area];
        if (cur != r || r->s->gone || r->s->ro || parked(*r->s) || audible_ || !r->s->log ||
            r->s->state == LogState::NotReady || rewriting(*r->s)) {
            kick();
            return;
        }
        if (r->phase && r->turn != r->s->turn) {
            auto n = std::make_shared<Recon>();
            r->shed(r->d);
            n->d = std::move(r->d);
            n->moves = std::move(r->moves);
            n->s = r->s;
            cur = n;
            kick();
            return;
        }
        if (!r->phase) {
            r->seen = r->s->seen_pos;
            r->top = r->s->log->h.pos;
            r->turn = r->s->turn;
            r->drops = r->s->drops;
            r->dropped = r->s->dropped;
            r->holds = holds_;
        }
        enter(*r->s);
    }
    bool done = recon_step(*r);
    std::lock_guard<std::mutex> l(mu_);
    leave(*r->s);
    if (done && recon_[r->s->area] == r)
        recon_[r->s->area].reset();
    kick();
}

void ChgLog::lost_put(const ScopeRef& s)
{
    std::vector<uint64_t> lost;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (!s->lost_due)
            return;
        s->lost_due = false;
        lost = s->lost;
    }
    std::string path = s->dir + "/" + kLogOwed;
    Owed o = Owed::get(path, s->id);
    o.pending = true;
    o.add(lost);
    o.put(path, s->id);
}

bool ChgLog::mounted(const ChgScope& s) const
{
    struct stat st;
    if (stat(s.root.c_str(), &st) != 0)
        return false;
    std::lock_guard<std::mutex> l(mu_);
    return !s.gone && !parked(s) && s.dev && st.st_dev == s.dev;
}

bool ChgLog::Recon::named(const std::string& root, const std::string& rel)
{
    size_t depth = 0;
    for (size_t a = 0; a <= rel.size(); depth++) {
        size_t b = std::min(rel.find('/', a), rel.size());
        std::string dir = a ? rel.substr(0, a - 1) : std::string();
        if (levels.size() <= depth)
            levels.emplace_back();
        Level& v = levels[depth];
        if (!v.read || v.dir != dir) {
            v = Level{};
            v.dir = dir;
            DIR* d = opendir((dir.empty() ? root : root + "/" + dir).c_str());
            if (!d)
                return true;
            errno = 0;
            while (dirent* e = readdir(d))
                v.names.insert(e->d_name);
            v.read = errno == 0;
            closedir(d);
            if (!v.read)
                return true;
        }
        if (!v.names.count(rel.substr(a, b - a)))
            return false;
        a = b + 1;
    }
    return true;
}

int ChgLog::Recon::raw_says(const std::string& rel, std::string& at) const
{
    for (size_t a = 0; a <= rel.size();) {
        size_t b = std::min(rel.find('/', a), rel.size());
        at = a ? rel.substr(0, a - 1) : std::string();
        auto it = raw.find(at);
        if (it == raw.end())
            return -1;
        if (!std::binary_search(it->second.begin(), it->second.end(), hash64(rel.substr(a, b - a)))) {
            at = rel.substr(0, b);
            return 1;
        }
        a = b + 1;
    }
    return 0;
}

void ChgLog::Recon::doubt(const std::string& entry)
{
    auto it = std::lower_bound(d.not_read.begin(), d.not_read.end(), entry);
    if (it == d.not_read.end() || *it != entry) {
        d.not_read.insert(it, entry);
        doubts.push_back(entry);
    }
    unsure = true;
}

void ChgLog::Recon::shed(LogDiff& of) const
{
    for (const std::string& e : doubts)
        of.not_read.erase(std::remove(of.not_read.begin(), of.not_read.end(), e), of.not_read.end());
}

void ChgLog::raw_look(Recon& r)
{
    std::vector<std::string> dirs;
    std::string at;
    while (!r.raw_want.empty() && dirs.size() < kRawSlice) {
        std::string dir = *r.raw_want.begin();
        r.raw_want.erase(r.raw_want.begin());
        if (!r.raw.count(dir) && !r.unread(dir + "/") && (dir.empty() || r.raw_says(dir, at) != 1))
            dirs.push_back(std::move(dir));
    }
    if (dirs.empty())
        return;
    auto each = [&r](const std::string& rel, int fault, std::vector<TreeEnt>& ents) {
        if (fault) {
            r.raw.erase(rel);
            fprintf(stderr, "funeos: chglog: %s/%s: %s, nothing in it is entered as removed\n", r.s->root.c_str(),
                    rel.c_str(), strerror(fault));
            r.doubt(rel + "/");
            return;
        }
        std::vector<uint64_t>& v = r.raw[rel];
        v.clear();
        for (const TreeEnt& e : ents)
            v.push_back(hash64(e.name));
        std::sort(v.begin(), v.end());
    };
    int got = raw_list(r.s->root, &stop_of(*r.s), dirs, each);
    if (got > 0 || stop_of(*r.s).load())
        return;
    r.raw_off = !got;
    r.raw_fail = got < 0;
    r.raw_want.clear();
}

int ChgLog::raw_gone(Recon& r, const std::string& rel)
{
    std::string at;
    if (!raw_list || r.raw_off)
        return 1;
    int says = r.raw_says(rel, at);
    if (says < 0 && !r.raw_fail) {
        r.raw_want.insert(rel_dir(rel));
        raw_look(r);
        if (stop_of(*r.s).load())
            return -1;
        if (r.raw_off)
            return 1;
        says = r.raw_says(rel, at);
    }
    if (says > 0 && (at == rel || !r.named(r.s->root, at)))
        return 1;
    r.doubt(says ? at + "/" : rel);
    return 0;
}

int ChgLog::gone(Recon& r, const std::string& rel, uint64_t to)
{
    if (r.unread(rel) || !card_rel_ok(rel))
        return 0;
    struct stat st;
    bool taken = false;
    if (lstat((r.s->root + "/" + rel).c_str(), &st) == 0) {
        taken = to && r.took(to);
        if (!taken && r.named(r.s->root, rel))
            return 0;
    } else if (errno != ENOENT && errno != ENOTDIR) {
        r.clean = r.lists_clean = false;
        return 0;
    }
    if (int sure = taken ? 1 : raw_gone(r, rel); sure <= 0)
        return sure;
    uint32_t swaps = swaps_;
    if (swap_open && swap_open(r.d.card)) {
        std::lock_guard<std::mutex> l(mu_);
        r.waits = swaps_ == swaps;
        return -1;
    }
    if (mounted(*r.s))
        return 1;
    if (stop_of(*r.s).load())
        return -1;
    r.clean = r.lists_clean = false;
    return 0;
}

bool ChgLog::recon_step(Recon& r)
{
    const LogDiff& d = r.d;
    uint64_t card = d.card;
    r.levels.clear();
    auto stop = [this, &r] { return stop_of(*r.s).load() || audible_.load(); };
    auto note = [&r](LogPut p) {
        if (p == LogPut::Full || p == LogPut::NotReady)
            r.clean = false;
        return p;
    };
    auto stale = [&r](const std::string& rel, int64_t size, int64_t mtime) {
        struct stat st;
        bool is = lstat((r.s->root + "/" + rel).c_str(), &st) == 0 && st.st_size == size &&
                  (int64_t)st.st_mtime >> 1 == mtime >> 1 && r.named(r.s->root, rel);
        r.clean = r.clean && is;
        return !is;
    };
    std::string owed_path = r.s->dir + "/" + kLogOwed;
    if (r.phase == kReStart) {
        r.me = ident_.unit();
        r.seed = seeding(card, LogKind::File);
        r.inherit = inherits(card, LogKind::File);
        r.owed = Owed::get(owed_path, card);
        r.stale = !d.before || r.owed.stamp != d.before->head().paths_stamp;
        moves_read(r.s);
        bool pending = r.owed.pending;
        {
            std::lock_guard<std::mutex> l(mu_);
            pending = pending && !r.s->own_doubt;
            if (!r.s->moves.empty()) {
                std::vector<MoveRow> all = std::move(r.s->moves);
                r.s->moves.clear();
                join_moves(all, std::move(r.moves));
                r.moves = std::move(all);
            }
        }
        r.redo = !r.owed.rows.empty() || r.owed.over || pending || r.dropped || r.stale;
        if (d.before == d.now && d.walked.empty() && r.moves.empty() && !r.redo && !r.owed.pending && !r.seed && !r.inherit) {
            r.phase = kReListScan;
            return false;
        }
        r.filed = true;
        r.owe = r.owed;
        r.owe.pending = true;
        r.owe.put(owed_path, card);
        r.owe = Owed{};
        r.after = 0;
        r.first = true;
        r.phase = kReTable;
        return false;
    }
    if (r.phase == kReTable) {
        std::vector<Recon::File> got;
        uint64_t last = r.after;
        int rc = scan_from(card, LogKind::File, r.after, r.first, [&](const LogRec& x) {
            Recon::File f;
            f.key = x.key;
            f.pos = x.pos;
            f.here = x.here;
            f.gone = x.tomb;
            f.origin = x.origin;
            LogEntry e;
            if (!x.tomb && log_parse(x.entry, e)) {
                f.gone = e.item.flags & kLogGone;
                f.size = e.item.size;
                f.mtime = e.item.mtime;
                f.crc = e.item.crc;
                f.type = file_type(e.item.name);
                f.dir = hash64(rel_dir(e.item.name));
            }
            got.push_back(f);
            last = x.key;
            return got.size() < kSlice;
        });
        if (rc < 0) {
            if (stop())
                return false;
            fprintf(stderr, "funeos: chglog: %s not read for the scan, its file entries wait for the next scan\n",
                    r.s->files.c_str());
            r.filed = r.clean = false;
            r.after = 0;
            r.first = true;
            r.phase = kReListScan;
            return false;
        }
        r.table.insert(r.table.end(), got.begin(), got.end());
        if (rc > 0) {
            r.after = last;
            r.first = false;
            return false;
        }
        r.phase = kRePrev;
        r.track = 0;
        r.offs.clear();
        return false;
    }
    auto readings = [&r](const Snapshot& s, std::vector<Recon::Read>& out, bool paths) {
        uint32_t end = std::min<uint32_t>(s.tracks(), r.track + kSlice);
        PathRec pr;
        for (; r.track < end; r.track++)
            if (r.offs.insert(s.track(r.track).path).second && s.rel(r.track, pr))
                out.push_back({hash64(pr.path), pr.size, pr.mtime, true, pr.cue_mtime != 0 || pr.cue_size > 0,
                               paths ? pr.path : std::string()});
        return r.track >= s.tracks();
    };
    auto by_key = [](const Recon::Read& a, const Recon::Read& c) { return a.key < c.key; };
    if (r.phase == kRePrev) {
        if (d.before && !r.owed.over && !readings(*d.before, r.prev, false))
            return false;
        std::sort(r.prev.begin(), r.prev.end(), by_key);
        r.offs.clear();
        r.track = 0;
        r.phase = kReNow;
        return false;
    }
    if (r.phase == kReNow) {
        if (!readings(*d.now, r.now, true))
            return false;
        std::sort(r.now.begin(), r.now.end(), by_key);
        r.offs.clear();
        r.at = 0;
        r.phase = kReMoves;
        return false;
    }
    if (r.phase == kReMoves) {
        for (; raw_list && r.raw_at < r.moves.size(); r.raw_at++)
            r.raw_want.insert(rel_dir(r.moves[r.raw_at].from));
        if (!r.raw_want.empty()) {
            raw_look(r);
            return false;
        }
        recon_moves(r);
        if (r.at < r.moves.size())
            return false;
        std::sort(r.moved.begin(), r.moved.end());
        if (!r.lrcs.empty() && lrc_moved)
            lrc_moved(card, r.lrcs);
        r.at = r.raw_at = 0;
        r.phase = kRePaths;
        return false;
    }
    if (r.phase == kRePaths) {
        size_t end = std::min(r.now.size(), r.at + kSlice);
        for (; r.at < end; r.at++) {
            if (!(r.at & 63) && stop())
                return false;
            const Recon::Read& n = r.now[r.at];
            const Recon::File* f = r.file(n.key);
            Recon::File fresh;
            if (std::binary_search(r.moved.begin(), r.moved.end(), n.key)) {
                LogRec x;
                LogEntry e;
                int got = lookup(card, LogKind::File, n.key, x);
                if (got < 0 && stop())
                    return false;
                r.clean = r.clean && got >= 0;
                fresh.key = n.key;
                fresh.pos = x.pos;
                fresh.here = x.here;
                fresh.origin = x.origin;
                fresh.gone = got <= 0 || x.tomb || !log_parse(x.entry, e) || (e.item.flags & kLogGone);
                fresh.size = e.item.size;
                fresh.mtime = e.item.mtime;
                f = got > 0 ? &fresh : nullptr;
            }
            const Recon::Read* p = Recon::read(r.owed.rows, n.key);
            if (!p)
                p = Recon::read(r.prev, n.key);
            bool live = f && !f->gone;
            LogBy by;
            int64_t was = live && p && p->mtime == kNoTime                                       ? kNoTime
                          : live && (f->origin == r.me || !f->origin || r.stale || r.held(n.path, by)) ? f->mtime
                          : live && p && p->present && f->pos <= r.seen      ? p->mtime
                                                                             : n.mtime;
            bool update = !live || f->size != (uint64_t)n.size || was >> 1 != n.mtime >> 1;
            if (!update) {
                if (!f->here)
                    here(card, LogKind::File, n.key, true);
                continue;
            }
            if (f && stale(n.path, n.size, n.mtime))
                continue;
            LogItem it;
            it.size = (uint64_t)n.size;
            it.mtime = n.mtime;
            it.name = n.path;
            it.flags = !f && r.seed ? kLogSeed : kLogFound;
            LogProv pv = it.flags == kLogFound ? r.prov(n.path) : LogProv();
            pv.at = n.mtime * 1000;
            if (note(change(card, LogKind::File, n.key, it, pv)) == LogPut::Full)
                r.owe.rows.push_back(p ? *p : Recon::Read{n.key, 0, 0, false, false, {}});
        }
        if (r.at < r.now.size())
            return false;
        r.prev.clear();
        r.prev.shrink_to_fit();
        r.owed = Owed{};
        r.at = 0;
        r.phase = kReSweep;
        return false;
    }
    if (r.phase == kReSweep) {
        for (const Recon::File& f : r.table)
            if (r.removals() && f.type == kTypeAudio && !f.gone && f.here && !Recon::read(r.now, f.key))
                r.drop.push_back(f.key);
        r.at = 0;
        r.then = kReSideList;
        r.phase = kReDrop;
        return false;
    }
    if (r.phase == kReDrop) {
        if (raw_list && !r.raw_off && !r.raw_fail && r.raw_at < r.drop.size()) {
            for (size_t end = std::min(r.drop.size(), r.raw_at + kStatSlice); r.raw_at < end; r.raw_at++) {
                LogRec cur;
                LogEntry e;
                if (stop())
                    return false;
                if (lookup(card, LogKind::File, r.drop[r.raw_at], cur) > 0 && !cur.tomb && log_parse(cur.entry, e))
                    r.raw_want.insert(rel_dir(e.item.name));
            }
            return false;
        }
        if (!r.raw_want.empty()) {
            raw_look(r);
            return false;
        }
        size_t end = std::min(r.drop.size(), r.at + kStatSlice);
        for (; r.at < end; r.at++) {
            LogRec cur;
            LogEntry e;
            int got = stop() ? -1 : lookup(card, LogKind::File, r.drop[r.at], cur);
            if (got < 0 && stop())
                return false;
            r.clean = r.clean && got >= 0;
            if (got <= 0 || cur.tomb || !log_parse(cur.entry, e) || (e.item.flags & kLogGone))
                continue;
            int left = gone(r, e.item.name);
            if (left < 0)
                return false;
            if (!left)
                continue;
            LogItem it;
            it.flags = kLogGone | kLogFound;
            it.name = e.item.name;
            note(change(card, LogKind::File, r.drop[r.at], it, r.prov(it.name)));
        }
        if (r.at < r.drop.size())
            return false;
        r.drop.clear();
        r.drop.shrink_to_fit();
        r.at = r.raw_at = 0;
        r.phase = r.then;
        return false;
    }
    if (r.phase == kReSideList) {
        if (!r.at) {
            r.covered = !d.walked.empty();
            r.lrc_listed = d.side_lrc;
            if (r.covered)
                r.side = d.side;
            r.lrc_dirs = d.lrc_dirs;
            std::sort(r.lrc_dirs.begin(), r.lrc_dirs.end());
            r.lrc_dirs.erase(std::unique(r.lrc_dirs.begin(), r.lrc_dirs.end()), r.lrc_dirs.end());
        }
        bool all = r.seed || r.inherit || r.redo || d.lrc_all;
        if ((r.covered && r.lrc_listed) || (!all && r.lrc_dirs.empty())) {
            r.now.clear();
            r.now.shrink_to_fit();
            r.at = 0;
            r.phase = kReSide;
            return false;
        }
        auto under = [&r](const std::string& dir) {
            if (std::binary_search(r.lrc_dirs.begin(), r.lrc_dirs.end(), dir))
                return true;
            for (size_t at = dir.find('/'); at != std::string::npos; at = dir.find('/', at + 1))
                if (std::binary_search(r.lrc_dirs.begin(), r.lrc_dirs.end(), dir.substr(0, at)))
                    return true;
            return false;
        };
        auto in_dirs = [&under](const std::string& path) {
            size_t cut = path.rfind('/');
            return under(cut == std::string::npos ? std::string() : path.substr(0, cut));
        };
        size_t end = std::min(r.now.size(), r.at + kStatSlice);
        struct stat st;
        for (; r.at < end; r.at++) {
            if (!(r.at & 63) && stop())
                return false;
            const Recon::Read& n = r.now[r.at];
            if (!all && !in_dirs(n.path))
                continue;
            std::string lrc = lrc_path(n.path);
            for (int k = 0; k < kLyricExts; k++) {
                std::string own = lyric_path(lrc, k);
                if (lstat((r.s->root + "/" + own).c_str(), &st) == 0 && S_ISREG(st.st_mode))
                    r.side.push_back({own, (int64_t)st.st_size, (int64_t)st.st_mtime});
            }
            std::string cue = lrc.substr(0, lrc.size() - 4) + ".cue";
            if (n.cue && !r.covered && lstat((r.s->root + "/" + cue).c_str(), &st) == 0 && S_ISREG(st.st_mode))
                r.side.push_back({cue, (int64_t)st.st_size, (int64_t)st.st_mtime});
        }
        if (r.at < r.now.size())
            return false;
        r.lrc_part = !all;
        r.lrc_walked.clear();
        for (const std::string& w : d.walked)
            if (r.lrc_part && under(w))
                r.lrc_walked.push_back(hash64(w));
        std::sort(r.lrc_walked.begin(), r.lrc_walked.end());
        r.covered = r.lrc_listed = true;
        r.now.clear();
        r.now.shrink_to_fit();
        r.at = 0;
        r.phase = kReSide;
        return false;
    }
    size_t got = 0;
    auto enter_file = [&](uint64_t key, const std::string& path, int64_t size, int64_t mtime, uint8_t type) {
        bool side = type == kTypeSide;
        const Recon::File* f = r.file(key);
        std::vector<uint8_t> b;
        bool read = false;
        if (f && !f->gone && f->size == (uint64_t)size) {
            bool same = f->mtime >> 1 == mtime >> 1 || (type == kTypeArt && f->origin && f->origin != r.me);
            if (!same && side && f->origin != r.me && f->crc) {
                read = read_file(r.s->root + "/" + path, b, 1u << 20);
                got += b.size();
                same = read && crc32(b.data(), b.size()) == f->crc;
            }
            if (same) {
                if (!f->here)
                    here(card, LogKind::File, key, true);
                return;
            }
        }
        if (f && stale(path, size, mtime))
            return;
        if (side && !read) {
            read = read_file(r.s->root + "/" + path, b, 1u << 20);
            got += b.size();
        }
        LogItem it;
        it.size = (uint64_t)size;
        it.mtime = mtime;
        it.crc = side && read ? crc32(b.data(), b.size()) : 0;
        it.name = path;
        it.flags = !f && r.seed ? kLogSeed : kLogFound;
        LogProv pv = it.flags == kLogFound ? r.prov(path) : LogProv();
        pv.at = mtime * 1000;
        note(change(card, LogKind::File, key, it, pv));
    };
    if (r.phase == kReSide) {
        if (!r.at) {
            r.keys.clear();
            r.dirs.clear();
            for (const SideFile& sf : r.side)
                r.keys.push_back(hash64(sf.path));
            for (const std::string& w : d.walked)
                r.dirs.push_back(hash64(w));
            std::sort(r.keys.begin(), r.keys.end());
            std::sort(r.dirs.begin(), r.dirs.end());
        }
        size_t end = std::min(r.side.size(), r.at + kSlice);
        for (; r.at < end && got < kReadSlice; r.at++) {
            if (!(r.at & 63) && stop())
                return false;
            const SideFile& sf = r.side[r.at];
            if (r.lrc_listed || lyric_ext(sf.path) < 0)
                enter_file(hash64(sf.path), sf.path, sf.size, sf.mtime, kTypeSide);
        }
        if (r.at < r.side.size())
            return false;
        for (const Recon::File& f : r.table) {
            bool lrc = f.type == kTypeLrc;
            if (!r.removals() || (f.type != kTypeSide && !lrc) || f.gone || !f.here || (lrc && !r.lrc_listed))
                continue;
            const std::vector<uint64_t>& in = lrc && r.lrc_part ? r.lrc_walked : r.dirs;
            bool listed = std::binary_search(in.begin(), in.end(), f.dir) ||
                          (!r.dirs.empty() && !std::binary_search(r.dirs.begin(), r.dirs.end(), f.dir));
            if (listed && !std::binary_search(r.keys.begin(), r.keys.end(), f.key))
                r.drop.push_back(f.key);
        }
        r.keys.clear();
        r.lrc_walked.clear();
        r.track = 0;
        r.at = 0;
        r.then = kReArt;
        r.phase = kReDrop;
        return false;
    }
    if (r.phase == kReArt) {
        const Snapshot& s = *d.now;
        uint32_t end = std::min<uint32_t>(s.albums(), r.track + kSlice);
        PathRec pr;
        for (; r.track < end; r.track++) {
            const LibAlbum& al = s.album(r.track);
            if (al.art_name == kNone || al.art_track == kNone || al.art_track >= s.tracks() ||
                !s.rel(al.art_track, pr))
                continue;
            std::string path = clean_rel(rel_dir(pr.path) + "/" + s.str(al.art_name));
            uint64_t key = hash64(path);
            auto at = std::lower_bound(r.keys.begin(), r.keys.end(), key);
            if (path.empty() || (at != r.keys.end() && *at == key))
                continue;
            r.keys.insert(at, key);
            enter_file(key, path, al.art_size, al.art_mtime, kTypeArt);
        }
        if (r.track < s.albums())
            return false;
        for (const Recon::File& f : r.table)
            if (r.removals() && f.type == kTypeArt && !f.gone && f.here &&
                !std::binary_search(r.keys.begin(), r.keys.end(), f.key))
                r.drop.push_back(f.key);
        r.at = 0;
        r.then = kReEpubs;
        r.phase = kReDrop;
        return false;
    }
    if (r.phase == kReEpubs) {
        if (!r.at) {
            r.keys.clear();
            for (const SideFile& f : d.epubs)
                r.keys.push_back(hash64(f.path));
            std::sort(r.keys.begin(), r.keys.end());
        }
        size_t end = std::min(d.epubs.size(), r.at + kSlice);
        for (; r.at < end; r.at++) {
            if (!(r.at & 63) && stop())
                return false;
            const SideFile& f = d.epubs[r.at];
            if (!r.unread(f.path))
                enter_file(hash64(f.path), f.path, f.size, f.mtime, kTypeEpub);
        }
        if (r.at < d.epubs.size())
            return false;
        for (const Recon::File& f : r.table)
            if (r.removals() && d.shelved && f.type == kTypeEpub && !f.gone && f.here &&
                !std::binary_search(r.keys.begin(), r.keys.end(), f.key))
                r.drop.push_back(f.key);
        r.table.clear();
        r.table.shrink_to_fit();
        r.after = 0;
        r.first = true;
        r.at = 0;
        r.then = kReListScan;
        r.phase = kReDrop;
        return false;
    }
    if (r.phase >= kReListScan && r.phase < kReEnd)
        return recon_lists(r);
    recon_end(r);
    return true;
}

bool ChgLog::rekey(uint64_t card, LogKind kind, uint64_t from, uint64_t to, const std::string& name)
{
    return rekey_at(card, kind, from, to, name) > 0;
}

int ChgLog::rekey_at(uint64_t card, LogKind kind, uint64_t from, uint64_t to, const std::string& name)
{
    LogRec cur;
    LogEntry e;
    int got = from == to ? 0 : lookup(card, kind, from, cur);
    if (got < 0)
        return -1;
    if (!got || cur.tomb || !log_parse(cur.entry, e) || (e.item.flags & kLogGone))
        return 1;
    LogItem add = e.item;
    add.flags |= kLogMoved;
    add.moved = from;
    add.name = name;
    if (move_entry(card, e, std::move(add), to, nullptr) && move_gone(card, e, nullptr))
        return 1;
    return lookup(card, kind, from, cur) < 0 ? -1 : 0;
}

namespace {

constexpr LogKind kMoveKinds[] = {LogKind::File, LogKind::Offset, LogKind::Pin, LogKind::Playlist, LogKind::History};
constexpr size_t kMoveScan = 4096, kMoveSlice = 1024;

const LogPair* pair_of(const std::vector<LogPair>& pairs, LogKind kind, std::string& name)
{
    std::string sub;
    if (kind != LogKind::File && kind != LogKind::Playlist)
        if (size_t cut = name.rfind('#'); cut != std::string::npos && cut + 1 < name.size() &&
                                          name.find_first_not_of("0123456789", cut + 1) == std::string::npos)
            sub = name.substr(cut);
    const LogPair* last = nullptr;
    for (const LogPair& p : pairs) {
        size_t n = p.from.size();
        if (p.dir ? name.size() > n && name.compare(0, n, p.from) == 0 && name[n] == '/'
                  : name == p.from || (!sub.empty() && name.size() == n + sub.size() && name.compare(0, n, p.from) == 0)) {
            name = p.to + name.substr(n);
            last = &p;
        }
    }
    return last;
}

bool kept(LogPut r) { return r != LogPut::Full && r != LogPut::NotReady; }

}

bool ChgLog::move_entry(uint64_t scope, const LogEntry& e, LogItem to, uint64_t key, const LogPair* theirs)
{
    LogEntry n = e;
    n.key = key;
    n.item = std::move(to);
    if (theirs) {
        n.hlc = theirs->entry.hlc;
        n.origin = theirs->entry.origin;
        n.clock = theirs->entry.clock;
        n.prov = theirs->entry.prov;
        n.item.flags = (uint8_t)((theirs->entry.item.flags & kLogFound) | (n.item.flags & kLogMoved));
    }
    LogRec have;
    LogEntry was;
    int got = lookup(scope, e.kind, key, have);
    if (got < 0)
        return false;
    bool live = got > 0 && !have.tomb && log_parse(have.entry, was) && !(was.item.flags & kLogGone);
    const bool row = e.kind == LogKind::PlRow;
    if (row && live)
        n.item.moved = std::max(n.item.moved, row_act(was));
    if (live && !theirs && (row ? row_act(was) : was.item.moved) == n.item.moved && was.item.value == n.item.value &&
        was.item.size == n.item.size && was.item.mtime == n.item.mtime)
        return true;
    if (row && got > 0 && !live)
        n.item.moved = std::max(n.item.moved, (have.tomb ? have.hlc : row_act(was)) + 1);
    if (got > 0 && !theirs && have.hlc >= n.hlc) {
        n.hlc = have.hlc + 1;
        n.origin = n.origin ? n.origin : ident_.unit();
        n.item.flags = (uint8_t)(n.item.flags & ~kLogSeed);
    }
    LogPut r = apply(scope, log_bytes(n));
    if (r == LogPut::Bad)
        r = change(scope, n.kind, key, n.item, n.prov);
    return kept(r);
}

bool ChgLog::move_gone(uint64_t scope, const LogEntry& e, const LogPair* theirs)
{
    LogEntry g = e;
    g.item = LogItem();
    g.item.flags = kLogGone | kLogMoved;
    g.item.moved = e.key;
    g.item.name = e.item.name;
    g.item.value = e.item.value;
    if (e.kind == LogKind::PlRow || e.kind == LogKind::Playlist) {
        g.item.flags = kLogGone;
        g.item.moved = e.kind == LogKind::PlRow ? row_act(e) + 1 : 0;
    }
    bool now = !theirs && (e.kind == LogKind::File || !e.hlc);
    if (!now) {
        g.hlc = theirs ? theirs->gone_hlc : e.hlc + 1;
        g.origin = theirs ? theirs->gone_origin : e.origin;
        LogPut r = apply(scope, log_bytes(g));
        if (r != LogPut::Bad)
            return kept(r);
    }
    return kept(change(scope, e.kind, e.key, g.item, e.prov));
}

bool ChgLog::list_rows(uint64_t card, const std::string& list, std::vector<LogEntry>& rows)
{
    uint64_t after = 0;
    for (int rc = 1, first = 1; rc; first = 0) {
        size_t n = 0;
        rc = scan_from(card, LogKind::PlRow, after, first, [&](const LogRec& x) {
            LogEntry r;
            std::string row;
            uint32_t c = 0;
            uint64_t before = 0;
            after = x.key;
            if (!x.tomb && log_parse(x.entry, r) && !(r.item.flags & kLogGone) && r.item.name == list &&
                row_split(r.item.value, row, c, before))
                rows.push_back(std::move(r));
            return ++n < kMoveScan;
        });
        if (rc < 0)
            return false;
    }
    return true;
}

int ChgLog::move_list(uint64_t card, const LogEntry& e, const std::string& to)
{
    std::vector<LogEntry> rows;
    std::unordered_map<uint64_t, uint64_t> keys;
    if (!list_rows(card, e.item.name, rows))
        return -1;
    struct Value {
        std::string row;
        uint32_t n = 0;
        uint64_t before = 0;
    };
    std::vector<Value> values(rows.size());
    for (size_t k = 0; k < rows.size(); k++) {
        Value& v = values[k];
        (void)row_split(rows[k].item.value, v.row, v.n, v.before);
        keys[rows[k].key] = row_key(to, v.row, v.n);
    }
    size_t put = 0;
    for (size_t k = 0; k < rows.size(); k++) {
        const LogEntry& r = rows[k];
        const Value& v = values[k];
        LogItem i = r.item;
        auto b = keys.find(v.before);
        i.name = to;
        i.value = row_value(v.row, v.n, b == keys.end() ? v.before : b->second);
        i.moved = row_act(r);
        if (!move_entry(card, r, std::move(i), keys[r.key], nullptr) || (++put % kMoveSlice == 0 && !put_now(card)))
            return -1;
    }
    LogItem list = e.item;
    list.name = to;
    if (!move_entry(card, e, std::move(list), hash64(to), nullptr) || !put_now(card))
        return -1;
    for (const LogEntry& r : rows)
        if (!move_gone(card, r, nullptr) || (++put % kMoveSlice == 0 && !put_now(card)))
            return -1;
    return move_gone(card, e, nullptr) ? 1 : -1;
}

int ChgLog::moved_here(uint64_t card, const std::vector<LogPair>& pairs, LogWalk& at)
{
    if (at.kind >= std::size(kMoveKinds) || pairs.empty())
        return 0;
    LogKind kind = kMoveKinds[at.kind];
    uint64_t scope = kind == LogKind::History ? 0 : card, after = at.after;
    struct Hit {
        LogEntry e;
        std::string to;
        const LogPair* pair;
    };
    std::vector<Hit> hits;
    size_t n = 0;
    int rc = audible_ ? -1 : scan_from(scope, kind, at.after, at.first, [&](const LogRec& x) {
        Hit h;
        after = x.key;
        if (!x.tomb && log_parse(x.entry, h.e) && !(h.e.item.flags & kLogGone) &&
            (kind != LogKind::Pin || h.e.item.value == std::string(1, '\0')) &&
            (kind != LogKind::History ||
             (h.e.item.value.size() >= 8 && take<uint64_t>((const uint8_t*)h.e.item.value.data()) == card))) {
            h.to = h.e.item.name;
            h.pair = pair_of(pairs, kind, h.to);
            if (h.pair && h.to != h.e.item.name)
                hits.push_back(std::move(h));
        }
        return ++n < kMoveScan && hits.size() < kMoveSlice;
    });
    if (rc < 0)
        return -1;
    for (const Hit& h : hits) {
        if (kind == LogKind::Playlist) {
            if (move_list(card, h.e, h.to) < 0)
                return -1;
            continue;
        }
        const LogPair* theirs = kind == LogKind::File && h.pair->theirs ? h.pair : nullptr;
        LogItem i = h.e.item;
        uint64_t key = 0;
        i.name = h.to;
        i.moved = h.e.key;
        i.flags |= kLogMoved;
        if (!log_key(kind, i.name, i.value, key) || (kind == LogKind::File && !card_rel_ok(i.name)))
            continue;
        if (!move_entry(scope, h.e, std::move(i), key, theirs) || !move_gone(scope, h.e, theirs))
            return -1;
    }
    if (!hits.empty() && !put_now(scope))
        return -1;
    at.after = after;
    at.first = false;
    if (!rc) {
        at.kind++;
        at.after = 0;
        at.first = true;
    }
    return at.kind < std::size(kMoveKinds);
}

bool ChgLog::put_now(uint64_t card)
{
    ScopeRef s;
    {
        std::lock_guard<std::mutex> l(mu_);
        s = scope(card, card ? (uint8_t)LogKind::File : (uint8_t)LogKind::History);
        if (!s || s->gone || s->ro || !s->log)
            return false;
        if (s->log->written == s->log->tail.size())
            return true;
    }
    return flush(s);
}

bool ChgLog::list_gone(uint64_t card, const LogEntry& entry, bool own)
{
    std::vector<LogEntry> rows;
    if (!list_rows(card, entry.item.name, rows))
        return false;
    rows.push_back(entry);
    size_t put = 0;
    for (LogEntry& g : rows) {
        const bool mine = own || std::tie(g.hlc, g.origin) > std::tie(entry.hlc, entry.origin);
        g.hlc = entry.hlc;
        g.origin = entry.origin;
        g.clock = entry.clock;
        g.prov = entry.prov;
        g.item.flags = kLogGone;
        g.item.moved = g.kind == LogKind::PlRow ? entry.hlc : 0;
        LogPut r = mine ? LogPut::Bad : apply(card, log_bytes(g));
        if (r == LogPut::Bad)
            r = change(card, g.kind, g.key, g.item, g.prov);
        if (!kept(r) || (++put % kMoveSlice == 0 && !put_now(card)))
            return false;
    }
    return put_now(card);
}

bool ChgLog::list_later(uint64_t card, const std::string& list, uint64_t seen)
{
    std::vector<LogEntry> rows;
    return !list_rows(card, list, rows) ||
           std::any_of(rows.begin(), rows.end(), [seen](const LogEntry& e) { return e.hlc > seen; });
}

bool ChgLog::restamp(uint64_t card, LogKind kind, uint64_t key, size_t& put)
{
    LogRec r;
    LogEntry e;
    int got = lookup(card, kind, key, r);
    if (got < 0)
        return false;
    if (!got || r.tomb || !log_parse(r.entry, e) || (e.item.flags & kLogGone))
        return true;
    std::vector<LogEntry> all;
    if (kind == LogKind::Playlist && !list_rows(card, e.item.name, all))
        return false;
    all.push_back(std::move(e));
    for (LogEntry& x : all) {
        x.item.moved = x.kind == LogKind::PlRow ? UINT64_MAX : 0;
        x.item.flags = 0;
        if (!kept(change(card, x.kind, x.key, x.item, x.prov)) || (++put % kMoveSlice == 0 && !put_now(card)))
            return false;
    }
    return true;
}

std::shared_ptr<const std::atomic<int>> ChgLog::keep(std::vector<LogKeep> items)
{
    auto done = std::make_shared<std::atomic<int>>(persist_ ? 0 : -1);
    if (persist_)
        persist_->call([this, done, items = std::move(items)] {
            size_t put = 0;
            bool ok = std::all_of(items.begin(), items.end(),
                                  [&](const LogKeep& i) { return restamp(i.card, i.kind, i.key, put); });
            *done = ok ? 1 : -1;
        });
    return done;
}

void ChgLog::raw_absent(const std::string& root, const std::atomic<bool>& stop, const std::vector<std::string>& rels,
                        const std::function<std::string(const std::string&)>& twin, std::vector<bool>& out)
{
    std::unordered_map<std::string, std::vector<std::pair<std::string, std::string>>> dirs;
    std::set<std::string> want, bad;
    auto each = [&](const std::string& rel, int fault, std::vector<TreeEnt>& ents) {
        if (fault)
            bad.insert(rel);
        auto& of = dirs[rel];
        of.clear();
        for (const TreeEnt& e : ents)
            of.push_back({twin(e.name), e.name});
    };
    std::function<int(const std::string&, const std::string&, size_t)> gone =
        [&](const std::string& dir, const std::string& rel, size_t at) {
            auto it = dirs.find(dir);
            if (bad.count(dir))
                return 0;
            if (it == dirs.end()) {
                want.insert(dir);
                return -1;
            }
            const size_t end = std::min(rel.find('/', at), rel.size());
            const std::string name = twin(rel.substr(at, end - at));
            int says = 1;
            for (const auto& x : it->second) {
                if (x.first != name)
                    continue;
                int in = end == rel.size() ? 0 : gone(dir.empty() ? x.second : dir + "/" + x.second, rel, end + 1);
                if (!in)
                    return 0;
                says = std::min(says, in);
            }
            return says;
        };
    for (;;) {
        for (size_t i = 0; i < rels.size(); i++)
            out[i] = out[i] && gone("", rels[i], 0) != 0;
        if (want.empty() || stop)
            return;
        std::vector<std::string> ask;
        for (; !want.empty() && ask.size() < kRawSlice; want.erase(want.begin()))
            ask.push_back(*want.begin());
        want.clear();
        int got = raw_list(root, &stop, ask, each);
        if (got <= 0) {
            if (got)
                out.assign(rels.size(), false);
            return;
        }
        for (const std::string& d : ask)
            if (!dirs.count(d))
                bad.insert(d);
    }
}

std::vector<bool> ChgLog::absent(uint64_t card, const std::vector<std::string>& rels,
                                 const std::function<std::string(const std::string&)>& twin)
{
    struct Names {
        bool read = false;
        std::vector<std::pair<std::string, std::string>> of;
    };
    std::vector<bool> out(rels.size());
    std::unordered_map<std::string, Names> dirs;
    ScopeRef s;
    {
        std::lock_guard<std::mutex> l(mu_);
        s = scope(card, (uint8_t)LogKind::File);
        if (!s || s->gone || parked(*s))
            return out;
        enter(*s);
    }
    const std::atomic<bool>& stop = stop_of(*s);
    std::function<bool(const std::string&, const std::string&, size_t)> there =
        [&](const std::string& dir, const std::string& rel, size_t at) {
            auto [it, made] = dirs.emplace(dir, Names());
            Names& n = it->second;
            DIR* d = made && !stop ? opendir((s->root + "/" + dir).c_str()) : nullptr;
            if (d) {
                errno = 0;
                while (dirent* e = stop ? nullptr : readdir(d))
                    n.of.push_back({twin(e->d_name), e->d_name});
                n.read = errno == 0 && !stop;
                closedir(d);
            }
            if (!n.read)
                return true;
            const size_t end = std::min(rel.find('/', at), rel.size());
            const std::string want = twin(rel.substr(at, end - at));
            return std::any_of(n.of.begin(), n.of.end(), [&](const auto& x) {
                return x.first == want &&
                       (end == rel.size() || there(dir.empty() ? x.second : dir + "/" + x.second, rel, end + 1));
            });
        };
    const bool on = mounted(*s);
    for (size_t i = 0; on && !stop && i < rels.size(); i++) {
        struct stat st;
        out[i] = card_rel_ok(rels[i]) && lstat((s->root + "/" + rels[i]).c_str(), &st) != 0 &&
                 (errno == ENOENT || errno == ENOTDIR) && !there("", rels[i], 0);
    }
    if (raw_list && on && !stop)
        raw_absent(s->root, stop, rels, twin, out);
    if (!on || stop || !mounted(*s))
        out.assign(rels.size(), false);
    std::lock_guard<std::mutex> l(mu_);
    leave(*s);
    return out;
}

bool ChgLog::recon_ran(Recon& r)
{
    std::unordered_map<uint64_t, size_t> to;
    auto taken = [&](size_t i) {
        auto it = to.find(hash64(r.moves[i].from));
        return it != to.end() && it->second > i;
    };
    bool chain = false;
    size_t n = r.moves.size(), last = n;
    for (size_t i = 0; i < n; i++) {
        r.moves[i].ran = false;
        to[hash64(r.moves[i].to)] = i;
    }
    for (size_t i = 0; i < n && !chain; i++)
        chain = taken(i);
    for (size_t i = chain ? n : 0; i-- && last == n;) {
        if (stop_of(*r.s).load() || audible_.load())
            return false;
        const MoveRow& m = r.moves[i];
        LogRec x;
        LogEntry e;
        if (lookup(r.d.card, LogKind::File, hash64(m.to), x) > 0 && !x.tomb && log_parse(x.entry, e) &&
            !(e.item.flags & kLogGone) && (e.item.flags & kLogMoved) && e.item.moved == hash64(m.from) &&
            e.item.size == (uint64_t)m.size && e.item.mtime >> 1 == m.mtime >> 1)
            last = i;
    }
    if (last == n)
        return true;
    to.clear();
    for (size_t i = 0; i <= last; i++)
        to[hash64(r.moves[i].to)] = i;
    for (size_t i = 0; i < last; i++)
        r.moves[i].ran = taken(i);
    return true;
}

void ChgLog::recon_moves(Recon& r)
{
    uint64_t card = r.d.card;
    if (!r.ran_known && !recon_ran(r))
        return;
    r.ran_known = true;
    auto rekey = [&](uint64_t scope, LogKind k, uint64_t from, uint64_t to, const std::string& name) {
        int put = rekey_at(scope, k, from, to, name);
        if (put < 0 && stop_of(*r.s).load())
            return false;
        r.clean = r.clean && put > 0;
        return true;
    };
    auto rebook = [&](uint64_t key, const std::string& from, const std::string& to) {
        LogRec cur;
        LogEntry e;
        int got = !key || to.size() > 0xFFFF ? 0 : lookup(card, LogKind::Book, key, cur);
        if (got < 0 && stop_of(*r.s).load())
            return false;
        r.clean = r.clean && got >= 0;
        if (got <= 0 || cur.tomb || !log_parse(cur.entry, e) || (e.item.flags & kLogGone))
            return true;
        std::string head, file;
        if (!book_split(e.item.value, head, file) || file != from)
            return true;
        LogItem add = e.item;
        add.value = book_join(head, to);
        add.flags = 0;
        add.moved = 0;
        LogPut p = change(card, LogKind::Book, key, add, e.prov);
        if (p == LogPut::Full || p == LogPut::NotReady)
            r.clean = false;
        return true;
    };
    size_t end = std::min(r.moves.size(), r.at + kSlice);
    for (; r.at < end; r.at++) {
        const Recon::Move& m = r.moves[r.at];
        if (m.ran || (m.from == m.to && m.from_sub == m.to_sub))
            continue;
        uint64_t ok = hash64(m.from), nk = hash64(m.to);
        bool met = r.met == m.from && r.met_to == m.to;
        int left = stop_of(*r.s).load() || audible_.load() ? -1 : met ? 1 : gone(r, m.from, ok == nk ? 0 : nk);
        if (left < 0)
            return;
        if (!left)
            continue;
        if (!met && !r.took(nk)) {
            r.clean = r.clean && !r.unread(m.to);
            continue;
        }
        LogRec cur, to;
        LogEntry e, te;
        bool was = !met && lookup(card, LogKind::File, ok, cur) > 0 && !cur.tomb && log_parse(cur.entry, e);
        bool entered = !met && (!was || (e.item.flags & kLogGone)) &&
                       lookup(card, LogKind::File, nk, to) > 0 && !to.tomb && log_parse(to.entry, te) &&
                       !(te.item.flags & kLogGone) && te.item.size == (uint64_t)m.size &&
                       te.item.mtime >> 1 == m.mtime >> 1;
        if (!met && !entered) {
            LogProv pv;
            if (was)
                pv = e.prov;
            LogItem gone;
            gone.flags = kLogGone | kLogMoved;
            gone.moved = ok;
            gone.name = m.from;
            LogPut a = change(card, LogKind::File, ok, gone, pv);
            LogItem add;
            add.flags = kLogMoved;
            add.moved = ok;
            add.name = m.to;
            add.size = (uint64_t)m.size;
            add.mtime = m.mtime;
            LogPut b = change(card, LogKind::File, nk, add, pv);
            if ((a == LogPut::NotReady || b == LogPut::NotReady) && stop_of(*r.s).load())
                return;
            if (a == LogPut::Full || a == LogPut::NotReady || b == LogPut::Full || b == LogPut::NotReady)
                r.clean = false;
        }
        if (!met) {
            r.moved.push_back(ok);
            r.moved.push_back(nk);
            r.met = m.from;
            r.met_to = m.to;
        }
        std::string otk = track_key(m.from, m.from_sub), ntk = track_key(m.to, m.to_sub);
        bool albums = m.from_album != m.to_album;
        if (!rekey(card, LogKind::Offset, hash64(otk), hash64(ntk), ntk) ||
            !rekey(card, LogKind::Pin, hash64(otk), hash64(ntk), ntk) ||
            !rekey(0, LogKind::History, hash64(otk, card), hash64(ntk, card), ntk) ||
            (albums && (!rekey(card, LogKind::Pin, m.from_album, m.to_album, m.album) ||
                        !rekey(card, LogKind::Book, m.from_album, m.to_album, m.album))) ||
            !rebook(m.to_album, m.from, m.to))
            return;
        r.lrcs.push_back({otk, ntk});
    }
}

bool ChgLog::recon_lists(Recon& r)
{
    const LogDiff& d = r.d;
    uint64_t card = d.card;
    size_t put = 0;
    auto note = [&](LogPut p) {
        if (p == LogPut::Full || p == LogPut::NotReady)
            r.lists_clean = false;
        else if (p == LogPut::Stored && ++put % kRowsFlush == 0 && !flush(r.s))
            r.lists_clean = false;
    };
    if (r.phase == kReListScan || r.phase == kReRowScan) {
        bool rows = r.phase == kReRowScan;
        size_t n = 0, bytes = 0;
        uint64_t last = r.after;
        std::vector<LogRec> got;
        int rc = scan_from(card, rows ? LogKind::PlRow : LogKind::Playlist, r.after, r.first,
                           [&](const LogRec& x) {
                               got.push_back(x);
                               last = x.key;
                               bytes += x.entry.size();
                               return ++n < kSlice && bytes < kReadSlice;
                           });
        if (rc < 0) {
            if (stop_of(*r.s).load() || audible_.load())
                return false;
            r.lists_clean = false;
            r.phase = kReEnd;
            return false;
        }
        for (LogRec& x : got) {
            LogEntry e;
            if (!rows) {
                r.list_bytes += kNodeBytes + sizeof(decltype(r.lists)::value_type) + x.entry.size();
                r.lists[x.key] = std::move(x);
            } else if (!x.tomb && log_parse(x.entry, e) && !(e.item.flags & kLogGone)) {
                auto [it, fresh] = r.rows.try_emplace(e.item.name);
                if (fresh)
                    r.list_bytes += kNodeBytes + sizeof(decltype(r.rows)::value_type) + e.item.name.size();
                size_t was = it->second.capacity();
                it->second.push_back(x.key);
                r.list_bytes += (it->second.capacity() - was) * sizeof(uint64_t);
            }
        }
        if (r.list_bytes > kListBytesMax) {
            bool say;
            {
                std::lock_guard<std::mutex> l(mu_);
                say = !r.s->lists_said;
                r.s->lists_said = true;
            }
            if (say)
                fprintf(stderr,
                        "funeos: chglog: %s holds over %zu bytes of list records, its lists are not reconciled\n",
                        r.s->files.c_str(), kListBytesMax);
            r.lists.clear();
            r.rows.clear();
            r.lists_clean = false;
            r.phase = kReEnd;
            return false;
        }
        r.after = rc > 0 ? last : 0;
        r.first = rc == 0;
        if (rc == 0) {
            r.phase = rows ? kReLists : kReRowScan;
            r.at = 0;
        }
        return false;
    }
    auto drop_rows = [&](const std::string& list, const std::unordered_set<uint64_t>& keep) {
        auto it = r.rows.find(list);
        if (it == r.rows.end())
            return;
        LogItem gone;
        gone.flags = kLogGone;
        gone.name = list;
        LogProv pv = r.prov(list);
        for (uint64_t k : it->second)
            if (!keep.count(k))
                note(found(card, LogKind::PlRow, k, gone, pv));
    };
    if (r.phase == kReLists) {
        size_t end = std::min(d.playlists.size(), r.at + kListSlice);
        for (; r.at < end; r.at++) {
            const std::string& list = d.playlists[r.at];
            uint64_t lk = hash64(list);
            if (r.listed.count(lk))
                continue;
            std::vector<uint8_t> raw;
            int st = read_or_tmp(r.s->root + "/" + list, raw, kListReadMax);
            int left = !st && r.removals() ? gone(r, list) : 0;
            if (left < 0)
                return false;
            r.listed.insert(lk);
            if (st < 0) {
                fprintf(stderr, "funeos: playlist %s: %s\n", list.c_str(), strerror(-st));
                r.lists_read = false;
                continue;
            }
            if (st && m3u_stations(list, raw))
                continue;
            LogItem li;
            li.name = list;
            LogProv pv = r.prov(list);
            auto have = r.lists.find(lk);
            if (!st) {
                li.flags = kLogGone;
                if (left) {
                    note(found(card, LogKind::Playlist, lk, li, pv, have == r.lists.end() ? nullptr : &have->second));
                    drop_rows(list, {});
                }
                continue;
            }
            if (have == r.lists.end()) {
                li.flags = seeding(card, LogKind::Playlist) ? kLogSeed : kLogFound;
                note(change(card, LogKind::Playlist, lk, li, li.flags == kLogFound ? pv : LogProv()));
            } else {
                note(found(card, LogKind::Playlist, lk, li, pv, &have->second));
            }
            std::string dir = list.find('/') == std::string::npos ? "" : dir_of(list);
            std::unordered_map<std::string, uint32_t> count;
            std::unordered_set<uint64_t> logged;
            auto lr = r.rows.find(list);
            if (lr != r.rows.end())
                logged.insert(lr->second.begin(), lr->second.end());
            std::unordered_set<uint64_t> keep;
            uint64_t prev = 0;
            for (const std::string& row : m3u_rows(m3u_parse(raw, dir, r.s->root))) {
                uint32_t c = count[row]++;
                uint64_t k = row_key(list, row, c);
                keep.insert(k);
                LogItem ri;
                ri.name = list;
                ri.value = row_value(row, c, prev);
                prev = k;
                if (!logged.count(k)) {
                    ri.flags = seeding(card, LogKind::PlRow) ? kLogSeed : kLogFound;
                    note(change(card, LogKind::PlRow, k, ri, ri.flags == kLogFound ? pv : LogProv()));
                } else {
                    note(found(card, LogKind::PlRow, k, ri, pv));
                }
            }
            drop_rows(list, keep);
        }
        if (r.at < d.playlists.size())
            return false;
        r.phase = kReListsGone;
        return false;
    }
    for (const auto& x : r.lists) {
        LogEntry e;
        if (r.listed.count(x.first) || x.second.tomb || !log_parse(x.second.entry, e) ||
            (e.item.flags & kLogGone) || !x.second.here || !r.removals())
            continue;
        int left = gone(r, e.item.name);
        if (left < 0)
            return false;
        r.listed.insert(x.first);
        if (!left)
            continue;
        r.left.push_back(e.item.name);
        LogItem li;
        li.flags = kLogGone;
        li.name = e.item.name;
        note(found(card, LogKind::Playlist, x.first, li, r.prov(li.name), &x.second));
    }
    for (const auto& x : r.rows) {
        bool gone_list = std::find(r.left.begin(), r.left.end(), x.first) != r.left.end();
        if (!gone_list && (r.listed.count(hash64(x.first)) || !r.removals()))
            continue;
        int left = gone_list ? 1 : gone(r, x.first);
        if (left < 0)
            return false;
        r.listed.insert(hash64(x.first));
        if (left)
            drop_rows(x.first, {});
        if (gone_list)
            r.left.erase(std::find(r.left.begin(), r.left.end(), x.first));
    }
    if (r.removals() && r.lists_clean && r.lists_read && r.full() && !d.partial) {
        walked(card, LogKind::Playlist);
        walked(card, LogKind::PlRow);
    }
    r.phase = kReEnd;
    return false;
}

void ChgLog::recon_end(Recon& r)
{
    bool waits;
    {
        std::lock_guard<std::mutex> l(mu_);
        waits = r.s->log && r.s->log->written < r.s->log->tail.size();
    }
    if (waits && !flush(r.s))
        r.clean = false;
    std::vector<uint64_t> lost;
    bool more;
    {
        std::lock_guard<std::mutex> l(mu_);
        ChgScope& s = *r.s;
        if (s.drops != r.drops || s.turn != r.turn)
            r.clean = false;
        if (r.clean && r.filed)
            s.dropped = false;
        s.compared = r.clean && r.lists_clean && !s.dropped;
        if (!s.looked && ((s.log ? s.log->h.seeds | s.log->h.inherit : 0) | s.owes) & kCardKinds & ~kWalkKinds) {
            opened_++;
            if (log_ready)
                persist_->call(log_ready);
        }
        s.looked = true;
        s.full = r.full() && r.lists_read;
        std::shared_ptr<Recon>& next = recon_next_[s.area];
        more = next != nullptr;
        bool room = s.state == LogState::Full && !(s.log && s.log->capped);
        if (!s.compared && !s.gone && !s.ro && (room || (!s.fixed() && holds_ != r.holds)) && !next) {
            next = std::make_shared<Recon>();
            next->d = r.d;
            r.shed(next->d);
            next->moves = r.moves;
            next->again = true;
        } else if (!r.clean) {
            s.moves = r.moves;
        }
        if (r.raw_fail && !next && !s.gone && !s.ro) {
            std::shared_ptr<Recon>& late = recon_late_[s.area];
            late = std::make_shared<Recon>();
            late->d = r.d;
            r.shed(late->d);
            late->d.before = late->d.now;
            late->moves = r.moves;
        }
        s.own_doubt = false;
        r.moves.clear();
        if (r.filed) {
            lost.swap(s.lost);
            s.lost_due = false;
        }
    }
    if (!r.filed)
        return;
    r.owe.stamp = r.stamp();
    r.owe.pending = !r.clean || r.unsure || more;
    if (!r.clean)
        r.owe.add(lost);
    r.owe.put(r.s->dir + "/" + kLogOwed, r.d.card);
    moves_put(r.s);
    if (r.clean && r.covered && r.lrc_listed && r.full() && r.removals())
        walked(r.d.card, LogKind::File);
    {
        std::lock_guard<std::mutex> l(mu_);
        if (!r.clean || r.s->gone || !r.s->log)
            return;
        r.s->seen_pos = r.top;
    }
    seen(r.s);
}

LogRest ChgLog::rest(uint64_t card)
{
    bool swap = card && swap_open && swap_open(card);
    std::lock_guard<std::mutex> l(mu_);
    LogRest r;
    ScopeRef s = scope(card, kLogKinds);
    if (!s || s->gone) {
        r.why = "no log";
        return r;
    }
    r.full = s->unit || s->full;
    r.why = parked(*s) || s->closed                               ? "held"
            : s->ro                                               ? "read only"
            : s->state == LogState::NotReady || !s->log           ? "not ready"
            : s->state != LogState::Ok                            ? "no room"
            : s->adding                                           ? "a list is being added"
            : !s->unit && (recon_[s->area] || recon_next_[s->area]) ? "being compared"
            : s->dropped || s->owes || !s->unfit.recs.empty()     ? "entries were lost"
            : !s->unit && !s->compared                            ? "not compared"
            : swap                                                ? "a song is being replaced"
                                                                  : "";
    r.settled = !*r.why;
    r.swap = swap && s->compared && strcmp(r.why, "a song is being replaced") == 0;
    return r;
}

bool ChgLog::swapped(uint64_t card, bool relist)
{
    ScopeRef s;
    if (relist) {
        std::lock_guard<std::mutex> l(mu_);
        s = scope(card, (uint8_t)LogKind::File);
    }
    if (s)
        moves_read(s);
    {
        std::lock_guard<std::mutex> l(mu_);
        bool held = false;
        for (std::shared_ptr<Recon>* r : {s ? &recon_[s->area] : nullptr, s ? &recon_next_[s->area] : nullptr})
            if (r && *r && (*r)->d.card == card) {
                join_moves(s->moves, std::move((*r)->moves));
                r->reset();
                held = true;
            }
        s = held && !s->gone && !s->ro ? s : nullptr;
        if (s) {
            s->own_doubt = false;
            s->compared = false;
        }
    }
    if (s) {
        moves_put(s);
        const std::string path = s->dir + "/" + kLogOwed;
        Owed o = Owed::get(path, s->id);
        o.pending = true;
        o.put(path, s->id);
    }
    std::lock_guard<std::mutex> l(mu_);
    swaps_++;
    for (const std::shared_ptr<Recon>& r : recon_)
        if (r)
            r->waits = false;
    kick();
    return s != nullptr;
}

bool ChgLog::start_over(uint64_t limit, const std::function<bool(uint64_t)>& lower)
{
    std::lock_guard<std::mutex> l(mu_);
    std::vector<ScopeRef> ahead;
    uint64_t low = 0;
    for (const ScopeRef& s : {card_, area_, unit_}) {
        uint64_t hwm = s && !s->gone ? std::max(top(*s), s->unfit.hwm) : 0;
        if (hwm > limit)
            ahead.push_back(s);
        else
            low = std::max(low, hwm);
    }
    if (!lower(low))
        return false;
    for (const ScopeRef& s : ahead) {
        s->over = true;
        s->closed = s->reopen = false;
        s->state = LogState::NotReady;
        s->want = true;
        open(s);
    }
    return true;
}

}
