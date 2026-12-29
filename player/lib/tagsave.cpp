#include "tagsave.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <initializer_list>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include "cards.h"
#include "util.h"

namespace fd {

namespace {

constexpr char kMagic[8] = {'f', 'u', 'n', 'e', 't', 'a', 'g', '1'};
constexpr uint64_t kBlock = 4096, kSector = 512, kStep = 256u << 10, kFlush = 1u << 20;
constexpr size_t kFixed = 64, kHeadCap = 4u << 20, kMissCap = 16;

struct Fd {
    int fd = -1;
    Fd() = default;
    explicit Fd(int f) : fd(f) {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() { reset(); }
    void reset(int f = -1)
    {
        if (fd >= 0)
            ::close(fd);
        fd = f;
    }
    explicit operator bool() const { return fd >= 0; }
};

struct Probe {
    uint64_t at = 0;
    uint32_t len = 0, crc = 0;
};

struct Piece {
    uint64_t at = 0, redo = 0;
    uint32_t len = 0, crc = 0;
};

struct Redo {
    uint64_t was = 0, now = 0, head = 0, bytes = 0, misses = 0;
    uint32_t id = 0;
    int64_t mtime = 0;
    std::string rel;
    std::vector<TagRange> ranges;
    std::vector<Probe> probes;
    std::vector<Piece> pieces;

    void split()
    {
        pieces.clear();
        bytes = 0;
        for (const TagRange& r : ranges)
            for (uint64_t k = 0; k < r.len; k += kStep) {
                uint64_t n = std::min(kStep, r.len - k);
                pieces.push_back({r.at + k, bytes, (uint32_t)n, 0});
                bytes += n;
            }
        uint64_t n = kFixed + ranges.size() * 16 + probes.size() * 16 + pieces.size() * 4 + rel.size();
        head = (n + kBlock - 1) / kBlock * kBlock;
        for (Piece& p : pieces)
            p.redo += head;
    }
};

void put(std::string& b, uint64_t v, int n)
{
    for (int i = 0; i < n; i++)
        b += (char)(v >> 8 * i);
}

uint64_t take(const uint8_t*& p, int n)
{
    uint64_t v = 0;
    for (int i = 0; i < n; i++)
        v |= (uint64_t)*p++ << 8 * i;
    return v;
}

std::string head_bytes(const Redo& r)
{
    std::string b;
    put(b, r.head, 8);
    put(b, r.was, 8);
    put(b, r.now, 8);
    put(b, (uint64_t)r.mtime, 8);
    put(b, r.ranges.size(), 4);
    put(b, r.probes.size(), 4);
    put(b, r.pieces.size(), 4);
    put(b, r.rel.size(), 4);
    for (const TagRange& x : r.ranges) {
        put(b, x.at, 8);
        put(b, x.len, 8);
    }
    for (const Probe& x : r.probes) {
        put(b, x.at, 8);
        put(b, x.len, 4);
        put(b, x.crc, 4);
    }
    for (const Piece& x : r.pieces)
        put(b, x.crc, 4);
    b += r.rel;
    b.resize((size_t)r.head - 16);
    std::string id, out(kMagic, sizeof kMagic);
    put(id, r.id, 4);
    b = id + b;
    put(out, crc32(b.data(), b.size()), 4);
    return out + b;
}

bool rel_ok(const std::string& s)
{
    if (s.empty() || s[0] == '/' || s.find('\0') != std::string::npos)
        return false;
    for (size_t a = 0; a <= s.size();) {
        size_t b = std::min(s.find('/', a), s.size());
        std::string_view part = std::string_view(s).substr(a, b - a);
        if (part.empty() || part == "." || part == "..")
            return false;
        a = b + 1;
    }
    return true;
}

bool pull(int fd, uint64_t off, void* dst, size_t n)
{
    uint8_t* p = (uint8_t*)dst;
    while (n > 0) {
        ssize_t k = pread(fd, p, n, (off_t)off);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0) {
            if (!k)
                errno = ENODATA;
            return false;
        }
        p += k;
        off += (uint64_t)k;
        n -= (size_t)k;
    }
    return true;
}

bool push(int fd, uint64_t off, const void* src, size_t n)
{
    const uint8_t* p = (const uint8_t*)src;
    while (n > 0) {
        ssize_t k = pwrite(fd, p, n, (off_t)off);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0) {
            if (!k)
                errno = EIO;
            return false;
        }
        p += k;
        off += (uint64_t)k;
        n -= (size_t)k;
    }
    return true;
}

bool sync_dir(int fd, int file) { return fsync(fd) == 0 || (errno == EINVAL && (file < 0 || fsync(file) == 0)); }

std::string redo_name(const std::string& rel, uint32_t id)
{
    char b[40];
    snprintf(b, sizeof b, "%016llx%08x%s", (unsigned long long)hash64(rel), id, kTagRedo);
    return b;
}

bool redo_list(int dir, std::vector<std::string>& out)
{
    int fd = ::openat(dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR* d = fd >= 0 ? fdopendir(fd) : nullptr;
    if (!d) {
        if (fd >= 0)
            ::close(fd);
        return false;
    }
    size_t end = strlen(kTagRedo);
    errno = 0;
    while (const dirent* e = readdir(d)) {
        std::string n = e->d_name;
        if (n.size() > end && n.compare(n.size() - end, end, kTagRedo) == 0)
            out.push_back(n);
        errno = 0;
    }
    int err = errno;
    closedir(d);
    errno = err;
    return !err;
}

bool on_fat(int fd)
{
    struct statfs v;
    return fstatfs(fd, &v) == 0 && (long)v.f_type == 0x4d44;
}

int open_dir(int at, const char* name, bool make)
{
    const int how = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    int fd = ::openat(at, name, how);
    if (fd >= 0 || errno != ENOENT || !make)
        return fd;
    if (::mkdirat(at, name, 0755) != 0 || !sync_dir(at, -1))
        return -1;
    return ::openat(at, name, how);
}

int open_tags(const std::string& root, bool make)
{
    Fd top(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (!top)
        return -1;
    Fd own(open_dir(top.fd, kCardDir, make));
    return own ? open_dir(own.fd, kTagDir, make) : -1;
}

int open_song(const std::string& root, const std::string& rel)
{
    return ::open((root + "/" + rel).c_str(), O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
}

std::vector<TagRange> blocks_of(const TagWrite& w)
{
    std::vector<TagRange> out;
    for (const TagRange& r : w.ranges) {
        if (!r.len)
            continue;
        uint64_t a = r.at / kBlock * kBlock, b = std::min(w.size, (r.at + r.len + kBlock - 1) / kBlock * kBlock);
        if (!out.empty() && a <= out.back().at + out.back().len)
            out.back().len = std::max(out.back().at + out.back().len, b) - out.back().at;
        else
            out.push_back({a, b - a});
    }
    if (out.empty() && w.size) {
        uint64_t a = (w.size - 1) / kBlock * kBlock;
        out.push_back({a, w.size - a});
    }
    return out;
}

bool probes_of(int fd, Redo& r)
{
    std::vector<uint64_t> at;
    for (size_t i = 0; i < r.ranges.size() && i < 8; i++)
        for (uint64_t k = 0; k < 8; k++) {
            if (k * kSector < r.ranges[i].len)
                at.push_back(r.ranges[i].at + k * kSector);
            at.push_back((r.ranges[i].at + r.ranges[i].len) / kSector * kSector + k * kSector);
        }
    for (uint64_t i = 0; i < 32 && r.bytes; i++) {
        uint64_t k = r.bytes / 32 * i;
        for (const TagRange& x : r.ranges) {
            if (k < x.len) {
                at.push_back((x.at + k) / kSector * kSector);
                break;
            }
            k -= x.len;
        }
    }
    for (uint64_t i = 0; i < 32; i++)
        at.push_back(r.was / 32 * i / kSector * kSector);
    std::sort(at.begin(), at.end());
    at.erase(std::unique(at.begin(), at.end()), at.end());
    for (uint64_t a : at) {
        uint8_t b[kSector];
        uint64_t end = std::min(r.was, r.now);
        if (a >= end)
            continue;
        size_t n = (size_t)std::min(kSector, end - a);
        if (!pull(fd, a, b, n))
            return false;
        r.probes.push_back({a, (uint32_t)n, crc32(b, n)});
    }
    return true;
}

enum class Whole : uint8_t { Yes, No, Part, Later, Unread };

Whole redo_open(int fd, Redo& r, std::vector<uint8_t>& buf, const std::function<bool()>& stopped)
{
    struct stat st;
    uint8_t h[kFixed];
    if (fstat(fd, &st) != 0)
        return Whole::Unread;
    uint64_t size = (uint64_t)st.st_size;
    if (size < kBlock)
        return Whole::No;
    if (!pull(fd, 0, h, sizeof h))
        return Whole::Unread;
    const uint8_t* p = h + sizeof kMagic;
    if (memcmp(h, kMagic, sizeof kMagic) != 0)
        return memcmp(h, kMagic, sizeof kMagic - 1) == 0 ? Whole::Later : Whole::No;
    uint32_t crc = (uint32_t)take(p, 4);
    r.id = (uint32_t)take(p, 4);
    uint64_t head = take(p, 8);
    if (head < kBlock || head > kHeadCap || head > size)
        return Whole::No;
    std::vector<uint8_t> all((size_t)head);
    if (!pull(fd, 0, all.data(), all.size()))
        return Whole::Unread;
    if (crc32(all.data() + 12, all.size() - 12) != crc)
        return Whole::No;
    p = all.data() + 24;
    r.was = take(p, 8);
    r.now = take(p, 8);
    r.mtime = (int64_t)take(p, 8);
    uint64_t nr = take(p, 4), np = take(p, 4), nc = take(p, 4), nl = take(p, 4);
    if (nr > head || np > head || nc > head || nl > head || kFixed + nr * 16 + np * 16 + nc * 4 + nl > head)
        return Whole::No;
    for (uint64_t i = 0; i < nr; i++) {
        TagRange x;
        x.at = take(p, 8);
        x.len = take(p, 8);
        if (!x.len || x.len > size || x.at > r.now || x.len > r.now - x.at)
            return Whole::No;
        r.ranges.push_back(x);
    }
    for (uint64_t i = 0; i < np; i++) {
        Probe x;
        x.at = take(p, 8);
        x.len = (uint32_t)take(p, 4);
        x.crc = (uint32_t)take(p, 4);
        if (x.len > kSector)
            return Whole::No;
        r.probes.push_back(x);
    }
    const uint8_t* sums = p;
    r.rel.assign((const char*)p + nc * 4, (size_t)nl);
    r.split();
    if (r.head != head || r.pieces.size() != nc || !rel_ok(r.rel))
        return Whole::No;
    if (size < r.head + r.bytes || size > r.head + r.bytes + kMissCap) {
        r.misses = kMissCap;
        return Whole::Part;
    }
    r.misses = size - r.head - r.bytes;
    for (Piece& x : r.pieces) {
        if (stopped())
            return Whole::Unread;
        x.crc = (uint32_t)take(sums, 4);
        if (!pull(fd, x.redo, buf.data(), x.len))
            return Whole::Unread;
        if (crc32(buf.data(), x.len) != x.crc)
            return Whole::Part;
    }
    return Whole::Yes;
}

bool redo_bytes(int fd, const Redo& r, uint64_t at, uint8_t* dst, size_t n)
{
    for (const Piece& p : r.pieces)
        if (at >= p.at && at + n <= p.at + p.len)
            return pull(fd, p.redo + at - p.at, dst, n);
    return false;
}

enum class Song : uint8_t { Old, Same, Odd, Other, Unread };

bool in_ranges(const Redo& r, uint64_t at)
{
    return std::any_of(r.ranges.begin(), r.ranges.end(), [at](const TagRange& x) { return at >= x.at && at - x.at < x.len; });
}

Song song_is(int song, int redo, const Redo& r)
{
    struct stat st;
    if (fstat(song, &st) != 0)
        return Song::Unread;
    uint64_t size = (uint64_t)st.st_size;
    if (!S_ISREG(st.st_mode) || size < std::min(r.was, r.now) || size > std::max(r.was, r.now))
        return Song::Other;
    size_t olds = 0, news = 0, odd = 0;
    for (const Probe& p : r.probes) {
        uint8_t a[kSector], b[kSector];
        if (!pull(song, p.at, a, p.len))
            return Song::Unread;
        bool was = crc32(a, p.len) == p.crc;
        if (!in_ranges(r, p.at)) {
            if (!was)
                return Song::Other;
            continue;
        }
        errno = 0;
        bool got = redo_bytes(redo, r, p.at, b, p.len), now = got && memcmp(a, b, p.len) == 0;
        if (!got && errno && errno != ENODATA)
            return Song::Unread;
        olds += was && !now;
        news += now && !was;
        odd += !was && !now;
    }
    if (odd * 2 > r.probes.size())
        return Song::Other;
    bool ours = (olds && news) || size != r.was || std::abs((int64_t)st.st_mtime - r.mtime) <= 2;
    if (odd && !ours)
        return Song::Odd;
    return size == r.was && !odd && !news ? Song::Old : Song::Same;
}

}

struct TagSave::Run {
    enum class At : uint8_t { Fill, Seal, Check, Grow, Write, Read, End };

    Fd dir, song, redo;
    std::string name;
    Redo r;
    TagWrite w;
    uint64_t size = 0, moved = 0, dirty = 0;
    bool moves = false, mine = false;
    At at = At::Fill;
    size_t k = 0;
    std::vector<uint8_t> buf = std::vector<uint8_t>((size_t)kStep);

    ~Run()
    {
        if (mine && redo && at <= At::Grow)
            drop();
    }
    void say(const char* what) const
    {
        int e = errno;
        fprintf(stderr, "funeos: tags %s: %s: %s\n", r.rel.c_str(), what, e ? strerror(e) : "sum differs");
        errno = e;
    }
    TagSaved fail(const char* what)
    {
        say(what);
        if (at < At::Grow)
            drop();
        return TagSaved::Failed;
    }
    bool drop()
    {
        bool ok = ::unlinkat(dir.fd, name.c_str(), 0) == 0 && sync_dir(dir.fd, redo.fd);
        int e = errno;
        redo.reset();
        errno = e;
        return ok;
    }
    void next(At a)
    {
        at = a;
        k = 0;
        dirty = 0;
    }
    bool same(int fd, uint64_t off, const Piece& p)
    {
        errno = 0;
        return pull(fd, off, buf.data(), p.len) && crc32(buf.data(), p.len) == p.crc;
    }
    bool flush(int fd, int other, uint64_t n)
    {
        dirty += n;
        if (dirty < kFlush)
            return true;
        dirty = 0;
        return fsync(other) == 0 && fdatasync(fd) == 0;
    }
    bool longer(uint64_t n)
    {
        return ftruncate(song.fd, (off_t)n) == 0 && fsync(redo.fd) == 0 && fsync(redo.fd) == 0 && fsync(song.fd) == 0;
    }
    bool stamp(int64_t s)
    {
        struct timespec t[2] = {{0, UTIME_OMIT}, {(time_t)s, 0}};
        return futimens(song.fd, t) == 0 && fsync(song.fd) == 0;
    }
    bool shorter(uint64_t n) { return ftruncate(song.fd, (off_t)n) == 0 && fsync(song.fd) == 0 && fsync(redo.fd) == 0; }
    uint32_t sum() const
    {
        uint32_t c = 0;
        for (const Piece& p : r.pieces) {
            uint64_t at[3] = {p.at, p.len, p.crc};
            c = crc32((const uint8_t*)at, sizeof at, c);
        }
        return c ? c : 1;
    }
    void forget(int fd, const TagRange& x)
    {
        posix_fadvise(fd, (off_t)x.at, (off_t)((x.len + kBlock - 1) / kBlock * kBlock), POSIX_FADV_DONTNEED);
    }
    TagSaved step();
};

TagSaved TagSave::Run::step()
{
    errno = 0;
    switch (at) {
    case At::Fill: {
        Piece& p = r.pieces[k];
        if (!tag_bytes(song.fd, size, w, p.at, buf.data(), p.len))
            return fail("song not read");
        p.crc = crc32(buf.data(), p.len);
        if (!push(redo.fd, p.redo, buf.data(), p.len) || !flush(redo.fd, song.fd, p.len)) {
            bool full = errno == ENOSPC || errno == EFBIG;
            fail("redo file not written");
            return full ? TagSaved::Full : TagSaved::Failed;
        }
        moved += p.len;
        if (++k == r.pieces.size())
            next(At::Seal);
        return TagSaved::More;
    }
    case At::Seal: {
        std::string h = head_bytes(r);
        if (fsync(song.fd) != 0 || fsync(redo.fd) != 0 || !push(redo.fd, 0, h.data(), h.size()) || fsync(redo.fd) != 0 || !sync_dir(dir.fd, redo.fd))
            return fail("redo file not written");
        w = {};
        posix_fadvise(redo.fd, 0, 0, POSIX_FADV_DONTNEED);
        std::string found(h.size(), 0);
        if (!pull(redo.fd, 0, &found[0], found.size()))
            return fail("redo file not read");
        if (found != h) {
            errno = 0;
            return fail("redo file");
        }
        next(At::Check);
        return TagSaved::More;
    }
    case At::Check: {
        const Piece& p = r.pieces[k];
        if (!same(redo.fd, p.redo, p))
            return fail("redo file");
        moved += p.len;
        if (++k == r.pieces.size())
            next(At::Grow);
        return TagSaved::More;
    }
    case At::Grow: {
        struct stat st;
        if (fstat(song.fd, &st) != 0)
            return fail("song not read");
        if (mine) {
            struct stat own;
            if (fstat(redo.fd, &own) != 0 || own.st_nlink == 0) {
                say("redo file gone");
                redo.reset();
                return TagSaved::Failed;
            }
            if ((uint64_t)st.st_size != r.was || (int64_t)st.st_mtime != r.mtime) {
                drop();
                return TagSaved::Changed;
            }
        }
        if ((uint64_t)st.st_size < r.now && (ftruncate(song.fd, st.st_size) != 0 || !longer(r.now))) {
            bool full = errno == ENOSPC || errno == EFBIG;
            say("song not made longer");
            if ((uint64_t)st.st_size == r.was && shorter(r.was) && stamp(r.mtime))
                drop();
            return full ? TagSaved::Full : TagSaved::Failed;
        }
        next(At::Write);
        return TagSaved::More;
    }
    case At::Write: {
        const Piece& p = r.pieces[k];
        if (!same(redo.fd, p.redo, p))
            return fail("redo file");
        if (!push(song.fd, p.at, buf.data(), p.len) || !flush(song.fd, redo.fd, p.len))
            return fail("song not written");
        moved += p.len;
        if (++k < r.pieces.size())
            return TagSaved::More;
        if (fsync(song.fd) != 0)
            return fail("song not written");
        for (const TagRange& x : r.ranges)
            forget(song.fd, x);
        next(At::Read);
        return TagSaved::More;
    }
    case At::Read: {
        const Piece& p = r.pieces[k];
        if (!same(song.fd, p.at, p))
            return fail("song after the write");
        moved += p.len;
        if (++k == r.pieces.size())
            next(At::End);
        return TagSaved::More;
    }
    case At::End: {
        struct stat st;
        if (fstat(song.fd, &st) != 0 || (uint64_t)st.st_size < r.now || !shorter(r.now) || !stamp(r.mtime + 2))
            return fail("song not closed");
        if (!drop())
            say("redo file not removed");
        return TagSaved::Done;
    }
    }
    return TagSaved::Failed;
}

TagForm tag_form(const std::string& root, const std::string& rel)
{
    TagForm f;
    f.rel = rel;
    Fd fd(::open((root + "/" + rel).c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    struct stat st;
    if (!rel_ok(rel) || !fd || fstat(fd.fd, &st) != 0 || !S_ISREG(st.st_mode))
        return f;
    f.size = (uint64_t)st.st_size;
    f.mtime = (int64_t)st.st_mtime;
    Format k = format_of(rel.c_str());
    Tags t;
    t.raw = &f.now;
    f.read = read_tags(fd.fd, f.size, k, t);
    if (!f.read)
        return f;
    RawTags want = tag_clean(f.now);
    want.title = want.title == "a" ? "b" : "a";
    TagWrite w;
    f.can = tag_write(fd.fd, f.size, k, want, kEditTitle, false, w) == TagResult::Ok &&
            tag_holds(fd.fd, f.size, k, w, want, false);
    return f;
}

static RawTags tag_merge(const RawTags& now, const RawTags& want, uint16_t set)
{
    static constexpr struct {
        uint16_t f;
        std::string RawTags::*m;
    } kFields[] = {{kEditTitle, &RawTags::title},   {kEditArtist, &RawTags::artist}, {kEditAlbum, &RawTags::album},
                   {kEditAlbumArtist, &RawTags::album_artist}, {kEditGenre, &RawTags::genre}, {kEditDate, &RawTags::date},
                   {kEditTrack, &RawTags::track},   {kEditTrack, &RawTags::tracks},  {kEditDisc, &RawTags::disc},
                   {kEditDisc, &RawTags::discs}};
    RawTags out = now;
    for (const auto& k : kFields)
        if (set & k.f)
            out.*k.m = want.*k.m;
    return out;
}

RawTags tags_shared(const std::vector<TagForm>& songs, uint16_t& mixed)
{
    RawTags out;
    mixed = 0;
    bool first = true;
    for (const TagForm& f : songs) {
        if (!f.read)
            continue;
        RawTags t = f.now;
        if (songs.size() > 1) {
            t.track.clear();
            t.disc.clear();
        }
        uint16_t ch = first ? 0 : tag_changes(out, t);
        if ((ch & kEditDate) && out.date.substr(0, 4) == t.date.substr(0, 4)) {
            out.date.resize(4);
            ch &= (uint16_t)~kEditDate;
        }
        mixed |= ch;
        if (std::exchange(first, false))
            out = std::move(t);
    }
    auto drop = [&](uint16_t f, std::initializer_list<std::string RawTags::*> l) {
        for (auto m : l)
            if (mixed & f)
                (out.*m).clear();
    };
    drop(kEditTitle, {&RawTags::title});
    drop(kEditArtist, {&RawTags::artist});
    drop(kEditAlbum, {&RawTags::album});
    drop(kEditAlbumArtist, {&RawTags::album_artist});
    drop(kEditGenre, {&RawTags::genre});
    drop(kEditDate, {&RawTags::date});
    drop(kEditTrack, {&RawTags::track, &RawTags::tracks});
    drop(kEditDisc, {&RawTags::disc, &RawTags::discs});
    return out;
}

std::vector<TagAsk> tags_asked(const std::vector<TagForm>& songs, const RawTags& want, uint16_t set)
{
    std::vector<TagAsk> out;
    for (const TagForm& f : songs) {
        if (!f.read || !f.can)
            continue;
        TagAsk a;
        a.rel = f.rel;
        a.size = f.size;
        a.mtime = f.mtime;
        a.want = tag_merge(f.now, want, set);
        if (songs.size() > 1) {
            a.want.track = f.now.track;
            a.want.disc = f.now.disc;
        }
        a.set = tag_changes(f.now, a.want);
        a.drop_artist_id = a.set & kEditArtist;
        if (a.set)
            out.push_back(std::move(a));
    }
    return out;
}

TagSave::TagSave() = default;
TagSave::~TagSave() = default;

TagSaved TagSave::start(const std::string& root, const TagAsk& ask)
{
    r_ = std::make_unique<Run>();
    Run& n = *r_;
    n.r.rel = ask.rel;
    auto quit = [this](TagSaved s) {
        r_.reset();
        return s;
    };
    if (!rel_ok(ask.rel))
        return quit(TagSaved::NoPlace);
    n.song.reset(open_song(root, ask.rel));
    struct stat st;
    if (!n.song || fstat(n.song.fd, &st) != 0) {
        n.say("song not opened");
        return quit(TagSaved::Failed);
    }
    if (!S_ISREG(st.st_mode) || (uint64_t)st.st_size != ask.size || (int64_t)st.st_mtime != ask.mtime)
        return quit(TagSaved::Changed);
    n.size = n.r.was = ask.size;
    n.r.mtime = ask.mtime;
    Format f = format_of(ask.rel.c_str());
    RawTags now_in;
    Tags tags;
    tags.raw = &now_in;
    if (!read_tags(n.song.fd, n.size, f, tags))
        return quit(TagSaved::NoPlace);
    const RawTags want = tag_clean(tag_merge(now_in, ask.want, ask.set));
    TagResult t = tag_write(n.song.fd, n.size, f, want, ask.set, ask.drop_artist_id, n.w);
    if (t == TagResult::Same)
        return quit(TagSaved::Same);
    if (t == TagResult::Unread) {
        n.say("song not read");
        return quit(TagSaved::Failed);
    }
    if (t != TagResult::Ok || !tag_holds(n.song.fd, n.size, f, n.w, want, ask.drop_artist_id))
        return quit(TagSaved::NoPlace);
    n.r.now = n.w.size;
    n.r.ranges = blocks_of(n.w);
    n.moves = n.w.moves;
    n.r.split();
    if (n.r.pieces.empty())
        return quit(TagSaved::NoPlace);
    if (!probes_of(n.song.fd, n.r)) {
        n.say("song not read");
        return quit(TagSaved::Failed);
    }
    n.r.split();
    if (n.r.head > kHeadCap)
        return quit(TagSaved::NoPlace);
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    n.r.id = (uint32_t)now.tv_nsec * 2654435761u ^ (uint32_t)now.tv_sec ^ (uint32_t)getpid() << 16;
    n.name = redo_name(ask.rel, n.r.id);
    n.dir.reset(open_tags(root, true));
    struct statvfs v;
    if (!n.dir || fstatvfs(n.dir.fd, &v) != 0) {
        n.say("tags folder");
        return quit(TagSaved::Failed);
    }
    std::string mark = n.name.substr(0, 16);
    std::vector<std::string> others;
    if (!redo_list(n.dir.fd, others)) {
        n.say("tags folder");
        return quit(TagSaved::Failed);
    }
    for (const std::string& other : others)
        if (other.compare(0, mark.size(), mark) == 0)
            return quit(TagSaved::Unfinished);
    if (on_fat(n.song.fd) && std::max(n.r.now, n.r.head + n.r.bytes + kMissCap) > 0xFFFFFFFFu)
        return quit(TagSaved::NoPlace);
    uint64_t need = n.r.head + n.r.bytes + (n.r.now > n.r.was ? n.r.now - n.r.was : 0) + ask.keep;
    if ((uint64_t)v.f_bavail * v.f_frsize < need)
        return quit(TagSaved::Full);
    n.redo.reset(::openat(n.dir.fd, n.name.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644));
    if (!n.redo) {
        n.say("redo file not made");
        return quit(TagSaved::Failed);
    }
    n.mine = true;
    if (flock(n.redo.fd, LOCK_EX | LOCK_NB) != 0) {
        n.say("redo file held");
        return quit(TagSaved::Failed);
    }
    return TagSaved::More;
}

TagSaved TagSave::step()
{
    TagSaved s = r_ ? r_->step() : TagSaved::Failed;
    if (s != TagSaved::More) {
        if (r_) {
            left_ = s != TagSaved::Done && r_->redo;
            crc_ = s == TagSaved::Done ? r_->sum() : 0;
            r_->mine = false;
        }
        r_.reset();
    }
    return s;
}

void TagSave::leave()
{
    if (r_)
        r_->mine = false;
    r_.reset();
}

bool TagSave::song_open() const { return r_ && r_->at >= Run::At::Grow; }
bool TagSave::song_written() const { return r_ && r_->at > Run::At::Grow; }
bool TagSave::moves() const { return r_ && r_->moves; }
uint64_t TagSave::done() const { return r_ ? r_->moved : 0; }
uint64_t TagSave::total() const { return r_ ? r_->r.bytes * 4 : 0; }

int tag_finish(const std::string& root, const std::function<bool()>& stop, std::vector<std::string>* songs)
{
    Fd dir(open_tags(root, false));
    int done = 0;
    auto stopped = [&stop] { return stop && stop(); };
    std::vector<std::string> names;
    if (dir && !redo_list(dir.fd, names))
        fprintf(stderr, "funeos: tags folder not read: %s\n", strerror(errno));
    for (const std::string& name : names) {
        if (stopped())
            break;
        TagSave::Run n;
        n.name = name;
        n.r.rel = name;
        n.dir.reset(::openat(dir.fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        n.redo.reset(::openat(dir.fd, name.c_str(), O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
        struct stat own;
        if (!n.redo ? errno == ENOENT
                    : flock(n.redo.fd, LOCK_EX | LOCK_NB) != 0 || (fstat(n.redo.fd, &own) == 0 && !own.st_nlink))
            continue;
        errno = n.redo ? 0 : errno;
        Whole whole = n.redo ? redo_open(n.redo.fd, n.r, n.buf, stopped) : Whole::Unread;
        if (stopped())
            break;
        if ((whole == Whole::Yes || whole == Whole::Part) && name != redo_name(n.r.rel, n.r.id))
            whole = Whole::No;
        auto kept = [&n](const char* why) { fprintf(stderr, "funeos: tags %s: %s, redo file kept\n", n.r.rel.c_str(), why); };
        auto mark = [&n] {
            if (!push(n.redo.fd, n.r.head + n.r.bytes + n.r.misses, "+", 1) || fsync(n.redo.fd) != 0)
                n.say("redo file not marked");
        };
        auto away = [&n](const char* why) {
            fprintf(stderr, "funeos: tags %s: %s, redo file removed\n", n.r.rel.c_str(), why);
            if (!n.drop())
                n.say("redo file not removed");
        };
        if (whole == Whole::Unread) {
            kept(strerror(errno));
            continue;
        }
        if (whole == Whole::Later) {
            kept("made by a later version");
            continue;
        }
        if (whole == Whole::No) {
            away("an edit that had not begun");
            continue;
        }
        n.song.reset(open_song(root, n.r.rel));
        if (!n.song && errno != ENOENT && errno != ENOTDIR) {
            kept(strerror(errno));
            continue;
        }
        if (!n.song) {
            if (whole == Whole::Part || n.r.misses >= kMissCap) {
                away("song gone");
                continue;
            }
            kept("song not at its place");
            mark();
            continue;
        }
        Song song = song_is(n.song.fd, n.redo.fd, n.r);
        if (song == Song::Unread) {
            kept(strerror(errno));
            continue;
        }
        if (song == Song::Other) {
            away("another song now");
            continue;
        }
        if (song == Song::Odd && n.r.misses >= kMissCap) {
            away("another song now");
            continue;
        }
        if (song == Song::Odd) {
            kept("song changed in places");
            mark();
            continue;
        }
        if (whole == Whole::Part) {
            if (song == Song::Old || n.r.misses >= kMissCap) {
                away(song == Song::Old ? "an edit that had not begun" : "redo file damaged");
                continue;
            }
            kept("redo file damaged");
            mark();
            continue;
        }
        n.next(TagSave::Run::At::Grow);
        TagSaved s = TagSaved::More;
        while (s == TagSaved::More && !stopped())
            s = n.step();
        if (s == TagSaved::Done) {
            fprintf(stderr, "funeos: tags %s: edit finished after a stop\n", n.r.rel.c_str());
            if (songs)
                songs->push_back(n.r.rel);
            done++;
        } else if (s == TagSaved::Failed && n.redo && !errno) {
            if (n.r.misses >= kMissCap)
                away("song not written as asked");
            else
                mark();
        }
    }
    return done;
}

}
