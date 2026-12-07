#include "zip.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <unistd.h>
#include <zlib.h>

#include "../lib/util.h"
#include "text.h"

namespace fd {

namespace {

constexpr uint32_t kSigLocal = 0x04034b50;
constexpr uint32_t kSigCd = 0x02014b50;
constexpr uint32_t kSigEocd = 0x06054b50;
constexpr uint32_t kSigLocator = 0x07064b50;
constexpr uint32_t kSigDesc = 0x08074b50;
constexpr uint32_t kEocdLen = 22;
constexpr uint32_t kCdLen = 46;
constexpr uint32_t kLocalLen = 30;
constexpr uint32_t kCdWindow = kCdLen + kZipNameMax + 65535;
constexpr uint16_t kBadFlags = 1u << 0 | 1u << 6 | 1u << 13;

uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }

uint32_t le32(const uint8_t* p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

bool pread_all(int fd, void* dst, size_t n, uint64_t at)
{
    uint8_t* d = (uint8_t*)dst;
    while (n) {
        ssize_t r = pread(fd, d, n, (off_t)at);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        d += r;
        n -= (size_t)r;
        at += (uint64_t)r;
    }
    return true;
}

struct CdSpan {
    uint32_t start, end;
};

bool pct_decode(std::string_view s, char* out, uint32_t cap, uint32_t& n)
{
    n = 0;
    for (size_t i = 0; i < s.size(); i++) {
        char c = s[i];
        if (c == '%') {
            if (i + 2 >= s.size())
                return false;
            int h = hex_nibble(s[i + 1]), l = hex_nibble(s[i + 2]);
            if (h < 0 || l < 0)
                return false;
            c = (char)(h * 16 + l);
            i += 2;
        }
        if (n == cap)
            return false;
        out[n++] = c;
    }
    return true;
}

bool ref_clean(const char* s, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        uint8_t c = (uint8_t)s[i];
        if (c < 0x20 || c == 0x7f || c == '\\')
            return false;
    }
    return utf8_strict(s, n);
}

bool seg_walk(const char* s, uint32_t sn, char* out, uint32_t& on)
{
    uint32_t i = 0;
    while (i <= sn) {
        uint32_t a = i;
        while (i < sn && s[i] != '/')
            i++;
        uint32_t len = i - a;
        i++;
        if (len == 0 || (len == 1 && s[a] == '.'))
            continue;
        if (len == 2 && s[a] == '.' && s[a + 1] == '.') {
            if (on == 0)
                return false;
            while (on > 0 && out[on - 1] != '/')
                on--;
            if (on > 0)
                on--;
            continue;
        }
        if ((on ? on + 1 : 0) + len > kZipNameMax)
            return false;
        if (on)
            out[on++] = '/';
        memcpy(out + on, s + a, len);
        on += len;
    }
    return true;
}

voidpf raw_take(voidpf arena, uInt items, uInt size)
{
    if (size && items > (size_t)-1 / size)
        return Z_NULL;
    return ((Arena*)arena)->alloc((size_t)items * size);
}

void raw_give(voidpf, voidpf) {}

struct CdWalk {
    uint8_t* win;
    uint8_t* loc;
    uint8_t* lx;
    uint32_t cd_size, cd_off, wbeg, wlen;
};

ReadStatus cd_entry(ReadJob& j, int fd, CdWalk& w, uint32_t pos, ZipEntry& z, CdSpan& s, uint64_t& rec)
{
    if (w.cd_size - pos < kCdLen)
        return j.refuse(ReadPart::Zip, ReadWhy::Cd);
    if (pos + kCdLen > w.wbeg + w.wlen) {
        w.wbeg = pos;
        w.wlen = std::min(kCdWindow, w.cd_size - pos);
        if (!pread_all(fd, w.win, w.wlen, (uint64_t)w.cd_off + pos))
            return ReadStatus::Io;
    }
    const uint8_t* r = w.win + (pos - w.wbeg);
    if (le32(r) != kSigCd)
        return j.refuse(ReadPart::Zip, ReadWhy::Cd);
    uint16_t flags = le16(r + 8), method = le16(r + 10);
    uint32_t crc = le32(r + 16), csize = le32(r + 20), usize = le32(r + 24);
    uint16_t nl = le16(r + 28), ml = le16(r + 30), kl = le16(r + 32), dstart = le16(r + 34);
    uint32_t local = le32(r + 42);
    rec = (uint64_t)kCdLen + nl + ml + kl;
    if (pos + rec > w.cd_size)
        return j.refuse(ReadPart::Zip, ReadWhy::Cd);
    if (csize == 0xFFFFFFFFu || usize == 0xFFFFFFFFu || local == 0xFFFFFFFFu || dstart == 0xFFFF)
        return j.refuse(ReadPart::Zip, ReadWhy::Zip64);
    if (dstart)
        return j.refuse(ReadPart::Zip, ReadWhy::Disk);
    if (flags & kBadFlags)
        return j.refuse(ReadPart::Zip, ReadWhy::Flags);
    if (method != 0 && method != 8)
        return j.refuse(ReadPart::Zip, ReadWhy::Method);
    if (method == 0 && csize != usize)
        return j.refuse(ReadPart::Zip, ReadWhy::Stored);
    if (nl == 0 || nl > kZipNameMax)
        return j.refuse(ReadPart::Zip, ReadWhy::Name);
    if (pos + kCdLen + nl + ml > w.wbeg + w.wlen) {
        w.wbeg = pos;
        w.wlen = std::min(kCdWindow, w.cd_size - pos);
        if (!pread_all(fd, w.win, w.wlen, (uint64_t)w.cd_off + pos))
            return ReadStatus::Io;
        r = w.win;
    }
    const uint8_t* name = r + kCdLen;
    const uint8_t* extra = name + nl;
    for (uint32_t i = 0; i + 4 <= ml;) {
        if (le16(extra + i) == 0x0001)
            return j.refuse(ReadPart::Zip, ReadWhy::Zip64);
        i += 4u + le16(extra + i + 2);
        if (i > ml)
            return j.refuse(ReadPart::Zip, ReadWhy::Extra);
    }
    if ((uint64_t)local + kLocalLen + nl > w.cd_off)
        return j.refuse(ReadPart::Zip, ReadWhy::Range);
    if (!pread_all(fd, w.loc, kLocalLen + nl, local))
        return ReadStatus::Io;
    if (le32(w.loc) != kSigLocal || le16(w.loc + 6) != flags || le16(w.loc + 8) != method ||
        le16(w.loc + 26) != nl || memcmp(w.loc + kLocalLen, name, nl) != 0)
        return j.refuse(ReadPart::Zip, ReadWhy::Local);
    if (le32(w.loc + 18) == 0xFFFFFFFFu || le32(w.loc + 22) == 0xFFFFFFFFu)
        return j.refuse(ReadPart::Zip, ReadWhy::Zip64);
    uint16_t lm = le16(w.loc + 28);
    uint64_t data = (uint64_t)local + kLocalLen + nl + lm;
    uint64_t end = data + csize;
    if (end > w.cd_off)
        return j.refuse(ReadPart::Zip, ReadWhy::Range);
    if (lm && !pread_all(fd, w.lx, lm, (uint64_t)local + kLocalLen + nl))
        return ReadStatus::Io;
    for (uint32_t i = 0; i + 4 <= lm;) {
        if (le16(w.lx + i) == 0x0001)
            return j.refuse(ReadPart::Zip, ReadWhy::Zip64);
        i += 4u + le16(w.lx + i + 2);
        if (i > lm)
            return j.refuse(ReadPart::Zip, ReadWhy::Extra);
    }
    if (flags & 8) {
        uint8_t d[4];
        if (end + 12 > w.cd_off)
            return j.refuse(ReadPart::Zip, ReadWhy::Range);
        if (!pread_all(fd, d, 4, end))
            return ReadStatus::Io;
        end += le32(d) == kSigDesc ? 16 : 12;
        if (end > w.cd_off)
            return j.refuse(ReadPart::Zip, ReadWhy::Range);
    }
    z.hash = (uint32_t)hash64(std::string_view((const char*)name, nl));
    z.meta = pos | (uint32_t)nl << 20 | (method == 8 ? 1u << 31 : 0u);
    z.data = (uint32_t)data;
    z.csize = csize;
    z.usize = usize;
    z.crc = crc;
    s = {local, (uint32_t)end};
    return ReadStatus::Ok;
}

}

bool RawInflate::init(Arena& arena)
{
    if (z_)
        return reset();
    z_stream* z = (z_stream*)arena.alloc(sizeof(z_stream));
    if (!z)
        return false;
    *z = z_stream{};
    z->zalloc = raw_take;
    z->zfree = raw_give;
    z->opaque = &arena;
    if (inflateInit2(z, -kRawBits) != Z_OK)
        return false;
    z_ = z;
    return true;
}

bool RawInflate::reset() { return z_ && inflateReset((z_stream*)z_) == Z_OK; }

RawStep RawInflate::step(const uint8_t* in, size_t n, size_t& used, uint8_t* out, size_t m, size_t& made)
{
    z_stream* z = (z_stream*)z_;
    used = made = 0;
    if (!z || !out || !m)
        return RawStep::Bad;
    z->next_in = const_cast<Bytef*>(in);
    z->avail_in = (uInt)n;
    z->next_out = out;
    z->avail_out = (uInt)m;
    int r = inflate(z, Z_NO_FLUSH);
    used = n - z->avail_in;
    made = m - z->avail_out;
    if (r == Z_STREAM_END)
        return RawStep::End;
    if (r == Z_OK || r == Z_BUF_ERROR)
        return RawStep::More;
    return r == Z_MEM_ERROR ? RawStep::Room : RawStep::Bad;
}

ReadStatus Zip::open(ReadJob& j, Arena& keep)
{
    fd_ = j.fd;
    e_ = nullptr;
    n_ = 0;
    if (j.size > kBookFileMax)
        return j.refuse(ReadPart::Zip, ReadWhy::Big);
    if (j.size < kEocdLen)
        return j.refuse(ReadPart::Zip, ReadWhy::Eocd);
    uint32_t span = (uint32_t)std::min<uint64_t>(j.size, kEocdSearch);
    uint8_t* win = (uint8_t*)j.work->alloc(std::max<uint32_t>(span, kCdWindow));
    if (!win)
        return j.no_room();
    uint64_t tail = j.size - span;
    if (!pread_all(fd_, win, span, tail))
        return ReadStatus::Io;
    int64_t at = -1;
    for (int64_t i = (int64_t)span - kEocdLen; i >= 0; i--)
        if (le32(win + i) == kSigEocd && (uint64_t)i + kEocdLen + le16(win + i + 20) == span) {
            at = i;
            break;
        }
    if (at < 0)
        return j.refuse(ReadPart::Zip, ReadWhy::Eocd);
    uint64_t eocd = tail + (uint64_t)at;
    const uint8_t* e = win + at;
    uint16_t disk = le16(e + 4), cd_disk = le16(e + 6), here = le16(e + 8), total = le16(e + 10);
    uint32_t cd_size = le32(e + 12), cd_off = le32(e + 16);
    if (eocd >= 20) {
        uint8_t lc[4];
        if (at >= 20)
            memcpy(lc, e - 20, 4);
        else if (!pread_all(fd_, lc, 4, eocd - 20))
            return ReadStatus::Io;
        if (le32(lc) == kSigLocator)
            return j.refuse(ReadPart::Zip, ReadWhy::Zip64);
    }
    if (disk == 0xFFFF || cd_disk == 0xFFFF || here == 0xFFFF || total == 0xFFFF || cd_size == 0xFFFFFFFFu ||
        cd_off == 0xFFFFFFFFu)
        return j.refuse(ReadPart::Zip, ReadWhy::Zip64);
    if (disk || cd_disk)
        return j.refuse(ReadPart::Zip, ReadWhy::Disk);
    if (here != total || total == 0 || total > kZipEntriesMax)
        return j.refuse(ReadPart::Zip, ReadWhy::Entries);
    if (cd_size > kCdMax || (uint64_t)cd_off + cd_size != eocd)
        return j.refuse(ReadPart::Zip, ReadWhy::Cd);
    ZipEntry* ents = (ZipEntry*)keep.alloc((size_t)total * sizeof(ZipEntry));
    CdSpan* spans = (CdSpan*)j.work->alloc((size_t)total * sizeof(CdSpan));
    uint8_t* loc = (uint8_t*)j.work->alloc(kLocalLen + kZipNameMax);
    char* other = (char*)j.work->alloc(kZipNameMax);
    uint8_t* lx = (uint8_t*)j.work->alloc(65535);
    uint32_t* hi = (uint32_t*)j.work->alloc((size_t)total * sizeof(uint32_t));
    if (!ents || !spans || !loc || !other || !lx || !hi)
        return j.no_room();
    CdWalk w{win, loc, lx, cd_size, cd_off, 0, 0};
    uint32_t pos = 0, count = 0;
    while (pos < cd_size) {
        if (count == total)
            return j.refuse(ReadPart::Zip, ReadWhy::Entries);
        uint64_t rec = 0;
        ReadStatus st = cd_entry(j, fd_, w, pos, ents[count], spans[count], rec);
        if (st != ReadStatus::Ok)
            return st;
        count++;
        pos += (uint32_t)rec;
        if (j.step())
            return ReadStatus::Time;
    }
    if (count != total)
        return j.refuse(ReadPart::Zip, ReadWhy::Entries);
    std::sort(spans, spans + count, [](const CdSpan& a, const CdSpan& b) { return a.start < b.start; });
    for (uint32_t i = 1; i < count; i++)
        if (spans[i].start < spans[i - 1].end)
            return j.refuse(ReadPart::Zip, ReadWhy::Overlap);
    std::sort(ents, ents + count, [](const ZipEntry& a, const ZipEntry& b) { return a.hash < b.hash; });
    e_ = ents;
    n_ = count;
    cd_ = cd_off;
    for (uint32_t a = 0; a < count;) {
        if (j.step())
            return ReadStatus::Time;
        uint32_t b = a + 1;
        while (b < count && ents[b].hash == ents[a].hash)
            b++;
        if (b > a + 1) {
            for (uint32_t x = a; x < b; x++) {
                uint32_t xn = 0;
                if (!name(x, (char*)loc, xn))
                    return ReadStatus::Io;
                hi[x] = (uint32_t)(hash64(std::string_view((const char*)loc, xn)) >> 32);
            }
        }
        for (uint32_t x = a; x + 1 < b; x++) {
            for (uint32_t y = x + 1; y < b; y++) {
                if (j.step())
                    return ReadStatus::Time;
                if (hi[y] != hi[x] || ents[y].name_len() != ents[x].name_len())
                    continue;
                uint32_t xn = 0, yn = 0;
                if (!name(x, (char*)loc, xn) || !name(y, other, yn))
                    return ReadStatus::Io;
                if (memcmp(loc, other, xn) == 0)
                    return j.refuse(ReadPart::Zip, ReadWhy::Repeat);
            }
        }
        a = b;
    }
    return ReadStatus::Ok;
}

bool Zip::name(uint32_t i, char* out, uint32_t& n) const
{
    n = 0;
    if (i >= n_)
        return false;
    uint32_t len = e_[i].name_len();
    if (!pread_all(fd_, out, len, cd_ + e_[i].cd_off() + kCdLen))
        return false;
    n = len;
    return true;
}

int Zip::find(std::string_view want) const
{
    if (want.empty() || want.size() > kZipNameMax)
        return kZipNone;
    uint32_t h = (uint32_t)hash64(want);
    const ZipEntry* lo = std::lower_bound(e_, e_ + n_, h, [](const ZipEntry& e, uint32_t v) { return e.hash < v; });
    char buf[kZipNameMax];
    for (const ZipEntry* p = lo; p < e_ + n_ && p->hash == h; p++) {
        if (p->name_len() != want.size())
            continue;
        uint32_t k = 0;
        if (!name((uint32_t)(p - e_), buf, k))
            return kZipIo;
        if (memcmp(buf, want.data(), k) == 0)
            return (int)(p - e_);
    }
    return kZipNone;
}

ReadStatus ZipRead::open(ReadJob& j, const Zip& z, uint32_t entry, uint64_t cap, ReadPart part)
{
    done_ = true;
    if (entry >= z.count())
        return j.refuse(ReadPart::Zip, ReadWhy::Range);
    e_ = z.at(entry);
    if (e_.usize > cap)
        return j.refuse(part, ReadWhy::Entry);
    if (e_.deflated() && e_.usize > std::max<uint64_t>(kInflateFloor, (uint64_t)kInflateRatio * e_.csize))
        return j.refuse(ReadPart::Inflate, ReadWhy::Ratio);
    Arena& a = scratch_ ? *scratch_ : *j.work;
    if (from_ != &a) {
        in_ = out_ = nullptr;
        inf_ = RawInflate{};
        inf_ready_ = false;
        from_ = &a;
    }
    if (!in_) {
        in_ = (uint8_t*)a.alloc(kReadChunk);
        out_ = (uint8_t*)a.alloc(kOutChunk);
        if (!in_ || !out_) {
            in_ = out_ = nullptr;
            return j.no_room();
        }
    }
    if (e_.deflated()) {
        if (!inf_ready_) {
            if (!inf_.init(a))
                return j.no_room();
            inf_ready_ = true;
        } else if (!inf_.reset()) {
            return j.no_room();
        }
    }
    fd_ = j.fd;
    in_at_ = e_.data;
    in_left_ = e_.csize;
    out_left_ = e_.usize;
    since_ = 0;
    crc_ = 0;
    in_pos_ = in_len_ = 0;
    end_ = false;
    done_ = false;
    return ReadStatus::Ok;
}

ReadStatus ZipRead::refill()
{
    size_t k = (size_t)std::min<uint64_t>(kReadChunk, in_left_);
    if (!pread_all(fd_, in_, k, in_at_))
        return ReadStatus::Io;
    in_at_ += k;
    in_left_ -= k;
    in_pos_ = 0;
    in_len_ = k;
    return ReadStatus::Ok;
}

ReadStatus ZipRead::finish(ReadJob& j)
{
    done_ = true;
    if (out_left_)
        return j.refuse(ReadPart::Inflate, ReadWhy::Short);
    if (e_.deflated() && (in_pos_ != in_len_ || in_left_))
        return j.refuse(ReadPart::Inflate, ReadWhy::Data);
    if (crc_ != e_.crc)
        return j.refuse(ReadPart::Inflate, ReadWhy::Crc);
    return ReadStatus::Ok;
}

ReadStatus ZipRead::next(ReadJob& j, const uint8_t*& p, size_t& n)
{
    n = 0;
    p = out_;
    if (done_)
        return ReadStatus::Ok;
    if (!e_.deflated()) {
        if (!in_left_)
            return finish(j);
        ReadStatus s = refill();
        if (s != ReadStatus::Ok)
            return s;
        out_left_ -= in_len_;
        crc_ = crc32(in_, in_len_, crc_);
        p = in_;
        n = in_len_;
        in_pos_ = in_len_;
        since_ += in_len_;
        if (since_ >= kCpuCheckBytes) {
            since_ = 0;
            if (j.spent())
                return ReadStatus::Time;
        }
        return ReadStatus::Ok;
    }
    for (;;) {
        if (end_)
            return finish(j);
        if (in_pos_ == in_len_ && in_left_) {
            ReadStatus s = refill();
            if (s != ReadStatus::Ok)
                return s;
        }
        size_t used = 0, made = 0;
        uint8_t one = 0;
        bool probe = out_left_ == 0;
        size_t room = probe ? 1 : (size_t)std::min<uint64_t>(kOutChunk, out_left_);
        RawStep st = inf_.step(in_ + in_pos_, in_len_ - in_pos_, used, probe ? &one : out_, room, made);
        in_pos_ += used;
        since_ += used + made;
        if (st == RawStep::Room)
            return j.no_room();
        if (st == RawStep::Bad)
            return j.refuse(ReadPart::Inflate, ReadWhy::Data);
        if (probe && made)
            return j.refuse(ReadPart::Inflate, ReadWhy::Long);
        if (st == RawStep::End)
            end_ = true;
        if (since_ >= kCpuCheckBytes) {
            since_ = 0;
            if (j.spent())
                return ReadStatus::Time;
        }
        if (made) {
            out_left_ -= made;
            crc_ = crc32(out_, made, crc_);
            n = made;
            return ReadStatus::Ok;
        }
        if (!end_ && !used) {
            if (in_pos_ < in_len_)
                return j.refuse(ReadPart::Inflate, ReadWhy::Data);
            if (!in_left_)
                return j.refuse(ReadPart::Inflate, ReadWhy::Short);
        }
    }
}

std::string_view zip_dir(std::string_view name)
{
    size_t k = name.rfind('/');
    return k == std::string_view::npos ? std::string_view() : name.substr(0, k);
}

Href href_zip(std::string_view base, std::string_view href, char* out, uint32_t& n, uint64_t& frag, bool self)
{
    n = 0;
    frag = 0;
    href = trim_space(href);
    size_t cut = href.find('#');
    std::string_view path = href.substr(0, cut);
    std::string_view tail = cut == std::string_view::npos ? std::string_view() : href.substr(cut + 1);
    if (path.find('?') != std::string_view::npos)
        return Href::Drop;
    if (!path.empty() && ((path[0] >= 'a' && path[0] <= 'z') || (path[0] >= 'A' && path[0] <= 'Z'))) {
        size_t k = 1;
        while (k < path.size() && ((path[k] >= 'a' && path[k] <= 'z') || (path[k] >= 'A' && path[k] <= 'Z') ||
                                   (path[k] >= '0' && path[k] <= '9') || path[k] == '+' || path[k] == '-' ||
                                   path[k] == '.'))
            k++;
        if (k < path.size() && path[k] == ':')
            return Href::Drop;
    }
    if (path.size() >= 2 && path[0] == '/' && path[1] == '/')
        return Href::Drop;
    char dec[kZipNameMax];
    uint32_t dn = 0;
    if (!pct_decode(path, dec, kZipNameMax, dn) || !ref_clean(dec, dn))
        return Href::Drop;
    if (!tail.empty()) {
        char fdec[kXmlValue];
        uint32_t fn = 0;
        if (!pct_decode(tail, fdec, kXmlValue, fn) || !ref_clean(fdec, fn))
            return Href::Drop;
        frag = hash64(std::string_view(fdec, fn));
    }
    uint32_t on = 0;
    if (dn == 0) {
        if (!self || base.empty() ||
            !seg_walk(base.data(), (uint32_t)std::min<size_t>(base.size(), kZipNameMax), out, on))
            return Href::Drop;
        n = on;
        return on ? Href::Ok : Href::Drop;
    }
    if (dec[0] != '/') {
        std::string_view dir = zip_dir(base);
        if (dir.size() > kZipNameMax || !seg_walk(dir.data(), (uint32_t)dir.size(), out, on))
            return Href::Drop;
    }
    if (!seg_walk(dec, dn, out, on) || on == 0)
        return Href::Drop;
    n = on;
    return Href::Ok;
}

}
