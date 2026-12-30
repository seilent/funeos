#include "tagwrite.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <strings.h>
#include <unistd.h>

#include "../audio/src/source.h"
#include "flacseek.h"
#include "ogg.h"
#include "util.h"

namespace fd {

namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint64_t kPad = 8192, kChunkPad = 1024;
constexpr size_t kBlockCap = 256 * 1024, kPlainCap = 2 << 20, kPiece = 64 * 1024, kPacketCap = 6 << 20;
constexpr uint32_t kId3Max = (1u << 28) - 1;

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
uint32_t be24(const uint8_t* p) { return (uint32_t)p[0] << 16 | p[1] << 8 | p[2]; }
uint16_t be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
uint64_t be64(const uint8_t* p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }
uint32_t le32(const uint8_t* p) { return (uint32_t)p[3] << 24 | p[2] << 16 | p[1] << 8 | p[0]; }
uint64_t le64(const uint8_t* p) { return (uint64_t)le32(p + 4) << 32 | le32(p); }
uint32_t syncsafe(const uint8_t* p) { return (uint32_t)(p[0] & 0x7F) << 21 | (p[1] & 0x7F) << 14 | (p[2] & 0x7F) << 7 | (p[3] & 0x7F); }

void num(Bytes& b, uint64_t v, int n, bool big)
{
    for (int i = 0; i < n; i++)
        b.push_back((uint8_t)(v >> 8 * (big ? n - 1 - i : i)));
}

void safe(Bytes& b, uint32_t v)
{
    for (int i = 3; i >= 0; i--)
        b.push_back((uint8_t)(v >> 7 * i & 0x7F));
}

void text(Bytes& b, std::string_view s) { b.insert(b.end(), s.begin(), s.end()); }

std::string upper(std::string s)
{
    for (char& c : s)
        if (c >= 'a' && c <= 'z')
            c -= 32;
    return s;
}

bool one_of(const std::string& s, std::initializer_list<const char*> l)
{
    return std::any_of(l.begin(), l.end(), [&s](const char* x) { return s == x; });
}

struct In {
    int fd;
    uint64_t size;
    bool failed = false;

    bool get(uint64_t off, void* dst, size_t n)
    {
        if (off > size || n > size - off)
            return false;
        uint8_t* p = (uint8_t*)dst;
        while (n > 0) {
            ssize_t r = pread(fd, p, n, (off_t)off);
            if (r < 0 && errno == EINTR)
                continue;
            if (r <= 0) {
                failed = true;
                return false;
            }
            p += r;
            off += (uint64_t)r;
            n -= (size_t)r;
        }
        return true;
    }

    bool block(uint64_t off, uint64_t n, Bytes& out, size_t cap = kBlockCap)
    {
        if (n > cap)
            return false;
        out.resize((size_t)n);
        return n == 0 || get(off, out.data(), (size_t)n);
    }
};

struct Out {
    std::vector<TagPiece> pieces;
    uint64_t pos = 0;

    void copy(uint64_t off, uint64_t len)
    {
        if (!len)
            return;
        pos += len;
        if (!pieces.empty() && pieces.back().copy && pieces.back().off + pieces.back().len == off)
            pieces.back().len += len;
        else
            pieces.push_back({true, off, len, {}});
    }
    void put(Bytes b)
    {
        if (b.empty())
            return;
        pos += b.size();
        if (!pieces.empty() && !pieces.back().bytes.empty() && pieces.back().bytes.size() + b.size() <= kPiece)
            pieces.back().bytes.insert(pieces.back().bytes.end(), b.begin(), b.end());
        else
            pieces.push_back({false, 0, 0, std::move(b)});
        pieces.back().len = pieces.back().bytes.size();
    }
    void zero(uint64_t n)
    {
        if (n < 4096) {
            put(Bytes((size_t)n));
            return;
        }
        pos += n;
        pieces.push_back({false, 0, n, {}});
    }
    void add(const Out& o)
    {
        for (const TagPiece& p : o.pieces) {
            if (p.copy)
                copy(p.off, p.len);
            else if (p.bytes.empty())
                zero(p.len);
            else
                put(p.bytes);
        }
    }
};

struct Edit {
    const RawTags& want;
    uint16_t set;
    bool drop_id;

    bool on(uint16_t f) const { return set & f; }
    Edit whole() const
    {
        uint16_t m = set;
        for (uint16_t f = 1; f < kEditAll; f <<= 1)
            if (!value(f).empty())
                m |= f;
        return {want, m, drop_id};
    }
    Edit gone(const RawTags& none) const { return {none, set, drop_id}; }
    std::string value(uint16_t f) const
    {
        switch (f) {
        case kEditTitle:
            return want.title;
        case kEditArtist:
            return want.artist;
        case kEditAlbum:
            return want.album;
        case kEditAlbumArtist:
            return want.album_artist;
        case kEditGenre:
            return want.genre;
        case kEditDate:
            return want.date;
        case kEditTrack:
            return pair(want.track, want.tracks);
        case kEditDisc:
            return pair(want.disc, want.discs);
        }
        return "";
    }
    static std::string pair(const std::string& n, const std::string& of)
    {
        return of.empty() ? n : (n.empty() ? "0" : n) + "/" + of;
    }
    std::vector<std::string> artists() const
    {
        std::vector<std::string> out;
        for (size_t a = 0; a < want.artist.size();) {
            size_t b = want.artist.find("; ", a);
            if (b == std::string::npos)
                b = want.artist.size();
            std::string s = trim(want.artist.substr(a, b - a));
            if (!s.empty())
                out.push_back(s);
            a = b + 2;
        }
        return out;
    }
};

const RawTags kNone;

std::u16string utf16(const std::string& s)
{
    std::u16string out;
    for (size_t i = 0; i < s.size();) {
        uint8_t c = (uint8_t)s[i];
        int n = c < 0x80 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
        uint32_t v = n ? c & (0x3F >> n) : c;
        for (int k = 1; k <= n && i + (size_t)k < s.size(); k++)
            v = v << 6 | ((uint8_t)s[i + (size_t)k] & 0x3F);
        i += (size_t)n + 1;
        if (v >= 0x10000) {
            v -= 0x10000;
            out += (char16_t)(0xD800 | v >> 10);
            out += (char16_t)(0xDC00 | (v & 0x3FF));
        } else {
            out += (char16_t)v;
        }
    }
    return out;
}

bool latin1(const std::string& s, std::string& out)
{
    out.clear();
    for (char16_t c : utf16(s)) {
        if (c > 0xFF)
            return false;
        out += (char)c;
    }
    return true;
}

struct IdFrame {
    std::string id;
    uint64_t off = 0, len = 0;
    bool drop = false;
};

struct IdTag {
    int ver = 3;
    uint8_t flags = 0;
    uint64_t at = 0, total = 0;
    bool plain = false;
    Bytes data;
    std::vector<IdFrame> frames;
};

std::string ascii_of(const uint8_t* p, size_t n, int enc)
{
    std::string s;
    size_t step = enc == 1 || enc == 2 ? 2 : 1, i = 0;
    bool big = enc == 2;
    if (enc == 1 && n >= 2 && (p[0] == 0xFE || p[0] == 0xFF)) {
        big = p[0] == 0xFE;
        i = 2;
    }
    for (; i + step <= n; i += step) {
        uint16_t c = step == 1 ? p[i] : big ? be16(p + i) : (uint16_t)(p[i + 1] << 8 | p[i]);
        if (!c)
            break;
        s += c < 0x80 ? (char)c : '?';
    }
    return upper(s);
}

bool id3_masked(const Edit& e, const std::string& id)
{
    return (e.on(kEditTitle) && one_of(id, {"TIT2", "TT2", "TSOT", "TST"})) ||
           (e.on(kEditArtist) && one_of(id, {"TPE1", "TP1", "TSOP", "TSP"})) ||
           (e.on(kEditAlbum) && one_of(id, {"TALB", "TAL", "TSOA", "TSA"})) ||
           (e.on(kEditAlbumArtist) && one_of(id, {"TPE2", "TP2", "TSO2", "TS2"})) ||
           (e.on(kEditGenre) && one_of(id, {"TCON", "TCO"})) ||
           (e.on(kEditDate) && (one_of(id, {"TYER", "TYE", "TDRC", "TDAT", "TDA", "TIME", "TIM"}) || (e.want.date.empty() && id == "TDOR"))) ||
           (e.on(kEditTrack) && one_of(id, {"TRCK", "TRK"})) || (e.on(kEditDisc) && one_of(id, {"TPOS", "TPA"}));
}

size_t id3_extra(int ver, uint16_t flags)
{
    if (ver == 3)
        return flags & 0x20 ? 1 : 0;
    return ver == 4 ? (flags & 0x40 ? 1 : 0) + (flags & 0x01 ? 4 : 0) : 0;
}

bool id3_open(In& in, uint64_t at, const Edit& e, IdTag& t)
{
    uint8_t h[10];
    if (!in.get(at, h, 10) || memcmp(h, "ID3", 3) != 0 || h[3] < 2 || h[3] > 4)
        return false;
    t.ver = h[3];
    t.at = at;
    uint64_t size = syncsafe(h + 6);
    t.total = 10 + size + (h[5] & 0x10 ? 10 : 0);
    t.flags = t.ver == 4 ? h[5] & 0xA0 : 0;
    uint64_t pos = at + 10, end = std::min(in.size, at + 10 + size);
    t.plain = (h[5] & 0x80) && t.ver < 4;
    if (t.plain) {
        Bytes raw;
        if (!in.block(pos, end - pos, raw, kPlainCap))
            return false;
        uint8_t prev = 0;
        for (uint8_t c : raw) {
            if (!(prev == 0xFF && c == 0))
                t.data.push_back(c);
            prev = c;
        }
        pos = 0;
        end = t.data.size();
    }
    auto get = [&](uint64_t off, void* d, size_t n) {
        if (!t.plain)
            return in.get(off, d, n);
        if (off > t.data.size() || n > t.data.size() - off)
            return false;
        memcpy(d, t.data.data() + off, n);
        return true;
    };
    if ((h[5] & 0x40) && t.ver >= 3) {
        uint8_t x[4];
        if (!get(pos, x, 4))
            return false;
        uint64_t n = t.ver == 4 ? syncsafe(x) : 4 + (uint64_t)be32(x);
        if (n < 6 || n > end - pos)
            return false;
        pos += n;
    }
    size_t hdr = t.ver == 2 ? 6 : 10;
    while (pos + hdr <= end) {
        uint8_t f[10];
        if (!get(pos, f, hdr))
            return false;
        if (!f[0])
            break;
        IdFrame x;
        x.id.assign((const char*)f, t.ver == 2 ? 3 : 4);
        uint64_t len = t.ver == 2 ? be24(f + 3) : t.ver == 4 ? syncsafe(f + 4) : be32(f + 4);
        bool named = std::all_of(x.id.begin(), x.id.end(), [](char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); });
        if (!named || len > end - pos - hdr || (t.ver == 4 && ((f[4] | f[5] | f[6] | f[7]) & 0x80)))
            return false;
        if (!len) {
            pos += hdr;
            continue;
        }
        x.off = pos;
        x.len = hdr + len;
        x.drop = id3_masked(e, x.id);
        if ((x.id == "TXXX" || x.id == "TXX") && (e.on(kEditArtist) || e.drop_id)) {
            uint8_t b[128];
            size_t n = (size_t)std::min<uint64_t>(sizeof b, len), from = id3_extra(t.ver, t.ver == 2 ? 0 : be16(f + 8)), to = from;
            if (!get(pos + hdr, b, n))
                return false;
            bool packed = t.ver == 4 && ((f[9] & 0x02) || (h[5] & 0x80));
            for (size_t i = from; i < n; i++)
                if (!(packed && i > from && b[i - 1] == 0xFF && b[i] == 0))
                    b[to++] = b[i];
            std::string k = to > from + 1 ? ascii_of(b + from + 1, to - from - 1, b[from]) : "";
            x.drop = (e.drop_id && k == "MUSICBRAINZ ARTIST ID") || (e.on(kEditArtist) && k == "ARTISTS");
        }
        t.frames.push_back(std::move(x));
        pos += hdr + len;
    }
    for (uint8_t b[4096]; pos < end;) {
        size_t n = (size_t)std::min<uint64_t>(sizeof b, end - pos);
        if (!get(pos, b, n) || std::any_of(b, b + n, [](uint8_t c) { return c; }))
            return false;
        pos += n;
    }
    return !in.failed;
}

void id3_frame(Bytes& b, int ver, const char* id, const std::string& v)
{
    Bytes d;
    if (ver == 4) {
        d.push_back(3);
        text(d, v);
    } else if (std::all_of(v.begin(), v.end(), [](char c) { return (uint8_t)c < 0x80; })) {
        d.push_back(0);
        text(d, v);
    } else {
        num(d, 0x01FFFE, 3, true);
        for (char16_t c : utf16(v))
            num(d, c, 2, false);
    }
    text(b, id);
    if (ver == 4)
        safe(b, (uint32_t)d.size());
    else
        num(b, d.size(), ver == 2 ? 3 : 4, true);
    if (ver > 2)
        num(b, 0, 2, true);
    b.insert(b.end(), d.begin(), d.end());
}

Edit id3_fill(const IdTag& t, const Edit& e)
{
    static const struct {
        uint16_t f;
        const char *v2, *v3, *v4;
    } kIds[] = {{kEditTitle, "TT2", "TIT2", "TIT2"},       {kEditArtist, "TP1", "TPE1", "TPE1"},
                {kEditAlbum, "TAL", "TALB", "TALB"},       {kEditAlbumArtist, "TP2", "TPE2", "TPE2"},
                {kEditGenre, "TCO", "TCON", "TCON"},       {kEditDate, "TYE", "TYER", "TDRC"},
                {kEditTrack, "TRK", "TRCK", "TRCK"},       {kEditDisc, "TPA", "TPOS", "TPOS"}};
    Edit w = e;
    for (const auto& k : kIds)
        if (!e.value(k.f).empty() && std::none_of(t.frames.begin(), t.frames.end(), [&k](const IdFrame& f) {
                return one_of(f.id, {k.v2, k.v3, k.v4});
            }))
            w.set |= k.f;
    return w;
}

Out id3_body(const IdTag& t, const Edit& e)
{
    static const struct {
        uint16_t f;
        const char *v2, *v3;
    } kIds[] = {{kEditTitle, "TT2", "TIT2"},  {kEditArtist, "TP1", "TPE1"}, {kEditAlbum, "TAL", "TALB"},
                {kEditAlbumArtist, "TP2", "TPE2"}, {kEditGenre, "TCO", "TCON"},  {kEditDate, "TYE", "TYER"},
                {kEditTrack, "TRK", "TRCK"},  {kEditDisc, "TPA", "TPOS"}};
    Out o;
    Bytes b;
    for (const auto& k : kIds) {
        std::string v = e.on(k.f) ? e.value(k.f) : "";
        if (v.empty())
            continue;
        const char* id = t.ver == 2 ? k.v2 : k.v3;
        if (k.f == kEditDate && t.ver == 4)
            id = "TDRC";
        else if (k.f == kEditDate && v.size() > 4 && v[4] == '-') {
            if (v.size() == 10 && v[7] == '-')
                id3_frame(b, t.ver, t.ver == 2 ? "TDA" : "TDAT", v.substr(8, 2) + v.substr(5, 2));
            v.resize(4);
        }
        if (k.f == kEditArtist && t.ver == 4) {
            v.clear();
            for (const std::string& a : e.artists())
                v += (v.empty() ? "" : std::string(1, '\0')) + a;
        }
        id3_frame(b, t.ver, id, v);
    }
    o.put(std::move(b));
    auto keep = [&](uint64_t off, uint64_t len) {
        if (t.plain)
            o.put(Bytes(t.data.begin() + (long)off, t.data.begin() + (long)(off + len)));
        else
            o.copy(off, len);
    };
    for (const IdFrame& f : t.frames)
        if (!f.drop)
            keep(f.off, f.len);
    return o;
}

bool id3_put(Out& o, const IdTag& t, const Out& body, uint64_t room)
{
    uint64_t size = std::max<uint64_t>(room, 10 + body.pos) - 10;
    if (size > kId3Max)
        return false;
    Bytes h;
    text(h, "ID3");
    h.push_back((uint8_t)t.ver);
    h.push_back(0);
    h.push_back(t.flags);
    safe(h, (uint32_t)size);
    o.put(std::move(h));
    o.add(body);
    o.zero(size - body.pos);
    return true;
}

bool id3_shrink(In& in, Out& o, uint64_t at, uint64_t total, const Edit& e)
{
    IdTag t;
    if (!id3_open(in, at, e.gone(kNone), t))
        return false;
    if (std::none_of(t.frames.begin(), t.frames.end(), [](const IdFrame& f) { return f.drop; })) {
        o.copy(at, total);
        return true;
    }
    return id3_put(o, t, id3_body(t, e.gone(kNone)), total);
}

uint64_t id3_size(In& in, uint64_t at)
{
    uint8_t h[10];
    if (!in.get(at, h, 10) || memcmp(h, "ID3", 3) != 0 || h[3] < 2 || h[3] > 4)
        return 0;
    return 10 + (uint64_t)syncsafe(h + 6) + (h[5] & 0x10 ? 10 : 0);
}

struct Lead {
    std::vector<TagRange> tags;
    uint64_t end = 0;
};

Lead leading(In& in)
{
    Lead l;
    for (int k = 0; k < kFlacId3Tags; k++) {
        uint64_t n = id3_size(in, l.end);
        if (!n || l.end + n > in.size)
            break;
        l.tags.push_back({l.end, n});
        l.end += n;
    }
    return l;
}

bool id3_lead(In& in, Out& o, const Lead& l, const Edit& e)
{
    for (const TagRange& r : l.tags)
        if (!id3_shrink(in, o, r.at, r.len, e))
            return false;
    return true;
}

void id3v1(In& in, Out& o, const Edit& e)
{
    Bytes b(128);
    if (!in.get(in.size - 128, b.data(), 128))
        return;
    auto field = [&](uint16_t f, size_t at, size_t n, const std::string& v) {
        if (!e.on(f))
            return;
        std::string s;
        if (!latin1(v, s))
            s.clear();
        s.resize(n);
        std::copy(s.begin(), s.end(), b.begin() + (long)at);
    };
    field(kEditTitle, 3, 30, e.want.title);
    field(kEditArtist, 33, 30, e.want.artist);
    field(kEditAlbum, 63, 30, e.want.album);
    field(kEditDate, 93, 4, e.want.date.substr(0, 4));
    if (e.on(kEditTrack) && !b[125]) {
        int n = atoi(e.want.track.c_str());
        b[126] = n > 0 && n < 256 ? (uint8_t)n : 0;
    }
    if (e.on(kEditGenre)) {
        int g = tag_genre(e.want.genre);
        b[127] = g < 0 ? 255 : (uint8_t)g;
    }
    o.put(std::move(b));
}

bool has_v1(In& in, uint64_t from)
{
    uint8_t b[3];
    return in.size >= from + 128 && in.get(in.size - 128, b, 3) && memcmp(b, "TAG", 3) == 0;
}

void v1_comment(In& in, Bytes& out)
{
    uint8_t b[30];
    if (!in.get(in.size - 31, b, sizeof b))
        return;
    size_t n = 0;
    while (n < sizeof b && b[n])
        n++;
    while (n && b[n - 1] == ' ')
        n--;
    if (!n)
        return;
    text(out, "COMM");
    num(out, 5 + n, 4, true);
    num(out, 0, 3, true);
    text(out, "eng");
    num(out, 0, 1, true);
    out.insert(out.end(), b, b + n);
}

bool id3_first(In& in, Out& o, const Lead& l, const Edit& e, bool& moves, bool v1 = false)
{
    IdTag t;
    uint64_t room = 0;
    if (!l.tags.empty()) {
        if (!id3_open(in, 0, e, t))
            return false;
        room = t.total;
    }
    Out body = id3_body(t, l.tags.empty() ? e.whole() : e);
    if (l.tags.empty() && v1 && body.pos) {
        Bytes b;
        v1_comment(in, b);
        body.put(std::move(b));
    }
    if (room || body.pos) {
        if (10 + body.pos > room) {
            room = 10 + body.pos + kPad;
            moves = true;
        }
        if (!id3_put(o, t, body, room))
            return false;
    }
    for (size_t k = 1; k < l.tags.size(); k++)
        if (!id3_shrink(in, o, l.tags[k].at, l.tags[k].len, e))
            return false;
    return true;
}

bool id3_has(In& in, const Lead& l, const Edit& e, std::initializer_list<const char*> ids)
{
    for (const TagRange& r : l.tags) {
        IdTag t;
        if (id3_open(in, r.at, e, t) &&
            std::any_of(t.frames.begin(), t.frames.end(), [&](const IdFrame& f) { return one_of(f.id, ids); }))
            return true;
    }
    return false;
}

struct ApeTag {
    uint64_t at = 0;
    bool found = false;
    uint32_t count = 0;
    std::vector<TagRange> keep;
    bool hit = false;
};

bool ape_masked(const Edit& e, const std::string& k)
{
    return (e.on(kEditTitle) && one_of(k, {"TITLE", "TITLESORT", "TITLE-SORT", "SORT_NAME"})) ||
           (e.on(kEditArtist) && one_of(k, {"ARTIST", "ARTISTS", "ARTISTSORT", "ARTIST-SORT", "SORT_ARTIST"})) ||
           (e.on(kEditAlbum) && one_of(k, {"ALBUM", "ALBUMSORT", "ALBUM-SORT", "SORT_ALBUM"})) ||
           (e.on(kEditAlbumArtist) && one_of(k, {"ALBUMARTIST", "ALBUM ARTIST", "ALBUM_ARTIST", "ALBUMARTISTSORT",
                                                 "ALBUM_ARTIST-SORT", "SORT_ALBUM_ARTIST"})) ||
           (e.on(kEditGenre) && k == "GENRE") || (e.on(kEditDate) && one_of(k, {"DATE", "YEAR", "RECORDED DATE"})) ||
           (e.on(kEditTrack) && one_of(k, {"TRACK", "TRACKNUMBER", "TRACK NUMBER", "TRACKTOTAL", "TOTALTRACKS"})) ||
           (e.on(kEditDisc) && one_of(k, {"DISC", "DISCNUMBER", "DISCTOTAL", "TOTALDISCS"})) ||
           (e.drop_id && k == "MUSICBRAINZ_ARTISTID");
}

bool ape_open(In& in, uint64_t end, const Edit& e, ApeTag& t)
{
    uint8_t f[32];
    t.at = end;
    if (end < 32 || !in.get(end - 32, f, 32) || memcmp(f, "APETAGEX", 8) != 0)
        return !in.failed;
    uint64_t size = le32(f + 12);
    uint32_t count = le32(f + 16), flags = le32(f + 20);
    if (le32(f + 8) != 2000 || size < 32 || size > end || count > 256)
        return false;
    uint64_t pos = end - size;
    t.found = true;
    t.at = pos;
    if (flags >> 31) {
        uint8_t h[32];
        if (pos < 32 || !in.get(pos - 32, h, 32) || memcmp(h, f, 20) != 0)
            return false;
        t.at = pos - 32;
    }
    for (uint32_t i = 0; i < count; i++) {
        uint8_t h[8], k[256];
        if (pos + 8 > end - 32 || !in.get(pos, h, 8))
            return false;
        size_t n = (size_t)std::min<uint64_t>(sizeof k, end - 32 - pos - 8);
        if (!in.get(pos + 8, k, n))
            return false;
        const uint8_t* z = (const uint8_t*)memchr(k, 0, n);
        if (!z)
            return false;
        uint64_t len = 8 + (uint64_t)(z - k) + 1 + le32(h);
        if (pos + len > end - 32)
            return false;
        std::string name = upper(std::string((const char*)k, (size_t)(z - k)));
        if (ape_masked(e, name)) {
            t.hit = true;
        } else if (name != "DUMMY") {
            t.keep.push_back({pos, len});
            t.count++;
        }
        pos += len;
    }
    return pos == end - 32;
}

void ape_put(Out& o, const ApeTag& t, const Edit& e, uint64_t old)
{
    static const struct {
        uint16_t f;
        const char* k;
    } kKeys[] = {{kEditTitle, "Title"}, {kEditArtist, "Artist"}, {kEditAlbum, "Album"}, {kEditAlbumArtist, "Album Artist"},
                 {kEditTrack, "Track"}, {kEditDisc, "Disc"},     {kEditDate, "Year"},   {kEditGenre, "Genre"}};
    Out body;
    Bytes b;
    uint32_t count = t.count;
    for (const auto& k : kKeys) {
        std::string v = e.on(k.f) ? e.value(k.f) : "";
        if (v.empty())
            continue;
        if (k.f == kEditArtist) {
            v.clear();
            for (const std::string& a : e.artists())
                v += (v.empty() ? "" : std::string(1, '\0')) + a;
        }
        num(b, v.size(), 4, false);
        num(b, 0, 4, false);
        text(b, k.k);
        b.push_back(0);
        text(b, v);
        count++;
    }
    body.put(std::move(b));
    for (const TagRange& r : t.keep)
        body.copy(r.at, r.len);
    if (!count && !old)
        return;
    constexpr uint64_t kItem = 14;
    uint64_t now = body.pos + 64, pad = now + kItem <= old ? old - now : now > old ? kChunkPad : 0;
    if (pad) {
        Bytes h;
        num(h, pad - kItem, 4, false);
        num(h, 2, 4, false);
        text(h, "Dummy");
        h.push_back(0);
        body.put(std::move(h));
        body.zero(pad - kItem);
        count++;
    }
    for (int foot = 0; foot < 2; foot++) {
        Bytes h;
        text(h, "APETAGEX");
        num(h, 2000, 4, false);
        num(h, body.pos + 32, 4, false);
        num(h, count, 4, false);
        num(h, foot ? 0x80000000u : 0xA0000000u, 4, false);
        num(h, 0, 8, false);
        if (foot)
            o.add(body);
        o.put(std::move(h));
    }
}

bool other_sound(In& in, uint64_t at)
{
    uint8_t h[12] = {};
    if (!in.get(at, h, sizeof h))
        return true;
    for (const char* m : {"RIFF", "FORM", "OggS", "fLaC", "MAC ", "wvpk", "DSD ", "FRM8", "caff"})
        if (!memcmp(h, m, 4))
            return true;
    for (const char* m : {"ftyp", "wide", "mdat", "moov", "free", "skip"})
        if (!memcmp(h + 4, m, 4))
            return true;
    return false;
}

TagResult mp3(In& in, const Edit& e, Out& o, bool& moves)
{
    Lead l = leading(in);
    bool v1 = has_v1(in, l.end);
    uint64_t end = in.size - (v1 ? 128 : 0);
    if (other_sound(in, l.end) || !mpeg_sound(in.fd, in.size, l.end, end) || !id3_first(in, o, l, e, moves, v1))
        return TagResult::NoPlace;
    ApeTag a;
    if (ape_open(in, end, e, a) && a.hit && a.at >= l.end) {
        o.copy(l.end, a.at - l.end);
        ape_put(o, a, e, end - a.at);
    } else {
        o.copy(l.end, end - l.end);
    }
    if (v1)
        id3v1(in, o, e);
    return TagResult::Ok;
}

TagResult ape(In& in, const Edit& e, Out& o)
{
    Lead l = leading(in);
    if (!id3_lead(in, o, l, e))
        return TagResult::NoPlace;
    bool v1 = has_v1(in, l.end);
    uint64_t end = in.size - (v1 ? 128 : 0);
    ApeTag a;
    if (!ape_open(in, end, e, a) || a.at < l.end)
        return TagResult::NoPlace;
    o.copy(l.end, a.at - l.end);
    ape_put(o, a, a.found ? e : e.whole(), end - a.at);
    if (v1)
        id3v1(in, o, e);
    return TagResult::Ok;
}

bool vorbis_masked(const Edit& e, const std::string& k) { return ape_masked(e, k); }

struct Comments {
    std::string vendor;
    std::vector<std::string> list;
    Bytes rest;
};

bool comments_open(const Bytes& b, size_t at, Comments& c)
{
    auto take = [&](std::string& s) {
        if (at + 4 > b.size())
            return false;
        size_t n = le32(&b[at]);
        at += 4;
        if (n > b.size() - at)
            return false;
        s.assign((const char*)b.data() + at, n);
        at += n;
        return true;
    };
    if (!take(c.vendor) || at + 4 > b.size())
        return false;
    uint32_t count = le32(&b[at]);
    at += 4;
    for (uint32_t i = 0; i < count; i++) {
        c.list.emplace_back();
        if (!take(c.list.back()))
            return false;
    }
    c.rest.assign(b.begin() + (long)at, b.end());
    return true;
}

void comments_edit(Comments& c, const Edit& e)
{
    std::vector<std::string> fresh;
    bool artists = false;
    std::vector<std::string> keep;
    for (std::string& s : c.list) {
        std::string k = upper(s.substr(0, s.find('=')));
        artists = artists || k == "ARTISTS";
        if (!vorbis_masked(e, k))
            keep.push_back(std::move(s));
    }
    auto add = [&](const char* k, const std::string& v) {
        if (!v.empty())
            fresh.push_back(std::string(k) + "=" + v);
    };
    if (e.on(kEditTitle))
        add("TITLE", e.want.title);
    if (e.on(kEditArtist))
        for (const char* k : {"ARTIST", "ARTISTS"})
            for (const std::string& a : e.artists())
                if (k[6] == 0 || artists)
                    add(k, a);
    if (e.on(kEditAlbum))
        add("ALBUM", e.want.album);
    if (e.on(kEditAlbumArtist))
        add("ALBUMARTIST", e.want.album_artist);
    if (e.on(kEditTrack)) {
        add("TRACKNUMBER", e.want.track);
        add("TRACKTOTAL", e.want.tracks);
    }
    if (e.on(kEditDisc)) {
        add("DISCNUMBER", e.want.disc);
        add("DISCTOTAL", e.want.discs);
    }
    if (e.on(kEditDate))
        add("DATE", e.want.date);
    if (e.on(kEditGenre))
        add("GENRE", e.want.genre);
    fresh.insert(fresh.end(), std::make_move_iterator(keep.begin()), std::make_move_iterator(keep.end()));
    c.list = std::move(fresh);
}

Bytes comments_bytes(const Comments& c, size_t room = 0)
{
    Bytes b;
    b.reserve(room);
    num(b, c.vendor.size(), 4, false);
    text(b, c.vendor);
    num(b, c.list.size(), 4, false);
    for (const std::string& s : c.list) {
        num(b, s.size(), 4, false);
        text(b, s);
    }
    return b;
}

bool names_song(const Comments& c)
{
    return std::any_of(c.list.begin(), c.list.end(), [](const std::string& s) {
        size_t eq = s.find('=');
        return eq != std::string::npos && !trim(s.substr(eq + 1)).empty() &&
               one_of(upper(s.substr(0, eq)),
                      {"TITLE", "ARTIST", "ARTISTS", "ALBUM", "ALBUMARTIST", "ALBUM ARTIST", "ALBUM_ARTIST"});
    });
}

struct FlacBlock {
    int type = 0;
    Out body;
};

TagResult flac(In& in, const Edit& e, Out& o, bool& moves)
{
    Lead l = leading(in);
    uint64_t start = l.end;
    if (!l.tags.empty()) {
        auto get = [&in](uint64_t a, void* b, size_t n) { return in.get(a, b, n); };
        start = flac_start(get, in.size, l.tags.back().at + 10, l.end);
        if (start < l.end)
            return TagResult::NoPlace;
    }
    uint8_t h[4];
    if (!in.get(start, h, 4) || memcmp(h, "fLaC", 4) != 0)
        return TagResult::NoPlace;
    std::vector<FlacBlock> blocks;
    std::vector<Comments> tags;
    std::vector<size_t> where;
    uint64_t pos = start + 4;
    for (bool last = false; !last;) {
        if (blocks.size() > 4096 || !in.get(pos, h, 4))
            return TagResult::NoPlace;
        last = h[0] & 0x80;
        uint64_t len = be24(h + 1);
        FlacBlock b;
        b.type = h[0] & 0x7F;
        if (b.type == 127 || pos + 4 + len > in.size)
            return TagResult::NoPlace;
        if (b.type == 4) {
            Bytes raw;
            Comments c;
            if (!in.block(pos + 4, len, raw, kPlainCap) || !comments_open(raw, 0, c))
                return TagResult::NoPlace;
            where.push_back(blocks.size());
            tags.push_back(std::move(c));
        } else if (b.type != 1) {
            b.body.copy(pos + 4, len);
        }
        if (b.type != 1)
            blocks.push_back(std::move(b));
        pos += 4 + len;
    }
    if (blocks.empty() || blocks[0].type != 0)
        return TagResult::NoPlace;
    bool named = std::any_of(tags.begin(), tags.end(), names_song), cover = false;
    for (const FlacBlock& b : blocks)
        cover = cover || b.type == 6;
    bool id3_named = !named && id3_has(in, l, e, {"TIT2", "TT2", "TPE1", "TP1", "TALB", "TAL", "TPE2", "TP2"});
    bool by_id3 = id3_named || (!named && !cover && id3_has(in, l, e, {"APIC", "PIC"}));
    if (tags.empty() && !by_id3) {
        Comments c;
        c.vendor = "funeOS";
        blocks.insert(blocks.begin() + 1, FlacBlock{4, {}});
        where.push_back(1);
        tags.push_back(std::move(c));
    }
    for (size_t i = 0; i < tags.size(); i++) {
        comments_edit(tags[i], i || by_id3 ? e.gone(kNone) : named ? e : e.whole());
        blocks[where[i]].body.put(comments_bytes(tags[i]));
    }
    if (!(by_id3 ? id3_first(in, o, l, id3_named ? e : Edit{e.want, kEditAll, e.drop_id}, moves) : id3_lead(in, o, l, e)))
        return TagResult::NoPlace;
    o.copy(l.end, start + 4 - l.end);
    uint64_t need = 0, room = pos - start - 4;
    for (const FlacBlock& b : blocks) {
        if (b.body.pos > 0xFFFFFF)
            return TagResult::NoPlace;
        need += 4 + b.body.pos;
    }
    uint64_t pad = need == room ? 0 : need + 4 <= room ? room - need - 4 : kPad;
    moves = moves || need > room || (need < room && need + 4 > room);
    bool padded = need != room;
    for (size_t i = 0; i < blocks.size(); i++) {
        Bytes bh;
        num(bh, (uint64_t)(blocks[i].type | (i + 1 == blocks.size() && !padded ? 0x80 : 0)) << 24 | blocks[i].body.pos, 4,
            true);
        o.put(std::move(bh));
        o.add(blocks[i].body);
    }
    while (padded) {
        uint64_t n = std::min<uint64_t>(pad, 0xFFFFFF);
        if (pad - n > 0 && pad - n < 4)
            n -= 4;
        padded = n != pad;
        Bytes bh;
        num(bh, (uint64_t)(padded ? 0x01 : 0x81) << 24 | n, 4, true);
        o.put(std::move(bh));
        o.zero(n);
        pad -= n + (padded ? 4 : 0);
    }
    o.copy(pos, in.size - pos);
    return TagResult::Ok;
}

struct Atom {
    uint64_t at = 0, body = 0, end = 0;
    std::string type;
};

bool atom_at(In& in, uint64_t pos, uint64_t end, Atom& a)
{
    uint8_t h[16];
    if (pos + 8 > end || !in.get(pos, h, 8))
        return false;
    uint64_t size = be32(h);
    a.at = pos;
    a.body = pos + 8;
    a.type.assign((const char*)h + 4, 4);
    if (size == 1) {
        if (!in.get(pos + 8, h + 8, 8))
            return false;
        size = be64(h + 8);
        a.body = pos + 16;
    } else if (size == 0) {
        size = end - pos;
    }
    if (size < a.body - pos || size > end - pos)
        return false;
    a.end = pos + size;
    return true;
}

bool atoms(In& in, uint64_t pos, uint64_t end, std::vector<Atom>& out)
{
    while (pos + 8 <= end) {
        Atom a;
        if (out.size() > 65536 || !atom_at(in, pos, end, a))
            return false;
        pos = a.end;
        out.push_back(std::move(a));
    }
    return true;
}

const Atom* named(const std::vector<Atom>& l, const char* type)
{
    for (const Atom& a : l)
        if (a.type == type)
            return &a;
    return nullptr;
}

void atom_put(Out& o, const char* type, const Out& body)
{
    Bytes h;
    num(h, body.pos + 8, 4, true);
    text(h, std::string_view(type, 4));
    o.put(std::move(h));
    o.add(body);
}

void item_put(Out& o, const char* type, uint32_t kind, const Bytes& v)
{
    Out d, a;
    Bytes h;
    num(h, kind, 4, true);
    num(h, 0, 4, true);
    h.insert(h.end(), v.begin(), v.end());
    d.put(std::move(h));
    atom_put(a, "data", d);
    atom_put(o, type, a);
}

std::string own_item(In& in, const Atom& a)
{
    std::vector<Atom> l;
    Bytes b;
    if (!atoms(in, a.body, a.end, l))
        return "";
    const Atom* n = named(l, "name");
    if (!n || n->end - n->body <= 4 || !in.block(n->body + 4, n->end - n->body - 4, b, 1024))
        return "";
    return upper(std::string(b.begin(), b.end()));
}

Out ilst_body(In& in, const std::vector<Atom>& items, const Edit& e)
{
    static const struct {
        uint16_t f;
        const char *k, *sort, *also;
    } kItems[] = {{kEditTitle, "\xA9nam", "sonm", ""},   {kEditArtist, "\xA9" "ART", "soar", ""},
                  {kEditAlbum, "\xA9" "alb", "soal", ""}, {kEditAlbumArtist, "aART", "soaa", ""},
                  {kEditGenre, "\xA9gen", "gnre", ""},   {kEditDate, "\xA9" "day", "", ""},
                  {kEditTrack, "trkn", "", ""},         {kEditDisc, "disk", "", ""}};
    Out o;
    for (const auto& k : kItems) {
        if (!e.on(k.f))
            continue;
        std::string v = e.value(k.f);
        if (v.empty())
            continue;
        Bytes b;
        if (k.f == kEditTrack || k.f == kEditDisc) {
            bool t = k.f == kEditTrack;
            int n = atoi((t ? e.want.track : e.want.disc).c_str()), of = atoi((t ? e.want.tracks : e.want.discs).c_str());
            num(b, 0, 2, true);
            num(b, (uint64_t)std::clamp(n, 0, 65535), 2, true);
            num(b, (uint64_t)std::clamp(of, 0, 65535), 2, true);
            if (t)
                num(b, 0, 2, true);
            item_put(o, k.k, 0, b);
        } else {
            text(b, v);
            item_put(o, k.k, 1, b);
        }
    }
    for (const Atom& a : items) {
        std::string own = a.type == "----" && (e.drop_id || e.on(kEditArtist)) ? own_item(in, a) : "";
        bool drop = (e.drop_id && own == "MUSICBRAINZ ARTIST ID") || (e.on(kEditArtist) && own == "ARTISTS");
        for (const auto& k : kItems)
            drop = drop || (e.on(k.f) && (a.type == k.k || a.type == k.sort));
        if (!drop)
            o.copy(a.at, a.end - a.at);
    }
    return o;
}

struct Step {
    Atom a;
    std::vector<Atom> kids;
    uint64_t skip = 0;
};

void step_put(In& in, Out& o, const std::vector<Step>& path, size_t k, const Out& ilst, uint64_t pad)
{
    const Step& s = path[k];
    Out body;
    body.copy(s.a.body, s.skip);
    bool done = false;
    const char* next = k + 1 < path.size() ? path[k + 1].a.type.c_str() : "ilst";
    for (const Atom& a : s.kids) {
        bool mine = !done && (k + 1 < path.size() ? a.at == path[k + 1].a.at : a.type == "ilst");
        if (mine) {
            done = true;
            if (k + 1 < path.size())
                step_put(in, body, path, k + 1, ilst, pad);
            else
                atom_put(body, next, ilst);
        } else if (k + 1 < path.size() || (a.type != "free" && a.type != "skip")) {
            body.copy(a.at, a.end - a.at);
        }
    }
    if (!done && k + 1 == path.size())
        atom_put(body, "ilst", ilst);
    if (k + 1 == path.size() && pad >= 8) {
        Out z;
        z.zero(pad - 8);
        atom_put(body, "free", z);
    }
    atom_put(o, s.a.type.c_str(), body);
}

Out meta_new(const Out& ilst)
{
    Out hd, m, body;
    Bytes h;
    num(h, 0, 8, true);
    text(h, "mdirappl");
    h.insert(h.end(), 9, 0);
    hd.put(std::move(h));
    body.zero(4);
    atom_put(body, "hdlr", hd);
    atom_put(body, "ilst", ilst);
    Out z;
    z.zero(kChunkPad);
    atom_put(body, "free", z);
    atom_put(m, "meta", body);
    return m;
}

TagResult mp4(In& in, const Edit& e, Out& o, bool& moves)
{
    std::vector<Atom> top;
    if (!atoms(in, 0, in.size, top))
        return TagResult::NoPlace;
    const Atom* moov = named(top, "moov");
    if (!moov || top[0].type != "ftyp")
        return TagResult::NoPlace;
    std::vector<Step> path(1);
    path[0].a = *moov;
    if (!atoms(in, moov->body, moov->end, path[0].kids))
        return TagResult::NoPlace;
    bool meta = false;
    Atom bare;
    uint64_t bare_end = 0;
    for (const Atom& u : path[0].kids) {
        if (u.type != "udta" || meta)
            continue;
        std::vector<Atom> kids, inner;
        if (u.end - u.body >= 4 && !atoms(in, u.body, u.end, kids)) {
            kids.clear();
            if (!atoms(in, u.body, u.end - 4, kids))
                return TagResult::NoPlace;
        }
        const Atom* m = named(kids, "meta");
        if (!m) {
            if (!bare_end) {
                bare = u;
                bare_end = kids.empty() ? u.body : kids.back().end;
            }
            continue;
        }
        if (m->end - m->body < 4 || !atoms(in, m->body + 4, m->end, inner))
            return TagResult::NoPlace;
        path.push_back({u, kids, 0});
        path.push_back({*m, inner, 4});
        meta = true;
    }
    std::vector<Atom> items;
    const Atom* old = meta ? named(path[2].kids, "ilst") : nullptr;
    if (old && !atoms(in, old->body, old->end, items))
        return TagResult::NoPlace;
    Out ilst = ilst_body(in, items, meta ? e : e.whole());
    if (old) {
        uint64_t have = old->end - old->at, need = ilst.pos + 8;
        for (const Atom& f : path[2].kids) {
            if (f.type != "free" && f.type != "skip")
                continue;
            uint64_t room = have + (f.end - f.at);
            if (f.at != old->end || need > room || (room - need && room - need < 8))
                continue;
            o.copy(0, old->at);
            atom_put(o, "ilst", ilst);
            if (room > need) {
                Out z;
                z.zero(room - need - 8);
                atom_put(o, "free", z);
            }
            o.copy(f.end, in.size - f.end);
            return TagResult::Ok;
        }
        if (need == have || need + 8 <= have) {
            o.copy(0, old->at);
            atom_put(o, "ilst", ilst);
            if (need + 8 <= have) {
                Out z;
                z.zero(have - need - 8);
                Out grown;
                atom_put(grown, "free", z);
                o.add(grown);
            }
            o.copy(old->end, in.size - old->end);
            return TagResult::Ok;
        }
    }
    bool last = moov->end == in.size;
    if (named(top, "moof"))
        return TagResult::NoPlace;
    uint8_t h[4];
    const Atom& tail = top.back();
    if (tail.end != in.size || !in.get(tail.at, h, 4) || (!last && !be32(h)))
        return TagResult::NoPlace;
    Out fresh;
    if (meta) {
        step_put(in, fresh, path, 0, ilst, kChunkPad);
    } else {
        Out body, user;
        user.copy(bare.body, bare_end - bare.body);
        user.add(meta_new(ilst));
        body.copy(moov->body, bare.at ? bare.at - moov->body : moov->end - moov->body);
        atom_put(body, "udta", user);
        if (bare.at)
            body.copy(bare.end, moov->end - bare.end);
        atom_put(fresh, "moov", body);
    }
    if (fresh.pos > 0xFFFFFFFFu)
        return TagResult::NoPlace;
    if (last) {
        o.copy(0, moov->at);
        uint64_t from = meta ? path[1].a.at : bare.at ? bare.at : moov->end;
        moves = moov->body != moov->at + 8 || std::any_of(path[0].kids.begin(), path[0].kids.end(), [from](const Atom& a) {
            return a.type == "trak" && a.at > from;
        });
    } else {
        o.copy(0, moov->at + 4);
        Bytes f;
        text(f, "free");
        o.put(std::move(f));
        o.copy(moov->at + 8, in.size - moov->at - 8);
    }
    o.add(fresh);
    return TagResult::Ok;
}

struct Chunk {
    std::string id;
    uint64_t at = 0, body = 0, len = 0;
};

struct ChunkForm {
    int head;
    bool big;
    uint64_t first;
    const char* id3;
};

bool chunks(In& in, const ChunkForm& f, uint64_t end, std::vector<Chunk>& out, uint64_t& stop)
{
    uint64_t pos = f.first;
    while (pos + (uint64_t)f.head <= end) {
        uint8_t h[12];
        if (out.size() > 1024 || !in.get(pos, h, (size_t)f.head))
            return false;
        Chunk c;
        c.id.assign((const char*)h, 4);
        c.at = pos;
        c.body = pos + (uint64_t)f.head;
        c.len = f.head == 12 ? be64(h + 4) : f.big ? be32(h + 4) : le32(h + 4);
        if (c.len > end - c.body)
            return false;
        pos = c.body + c.len + (c.len & 1);
        out.push_back(std::move(c));
    }
    stop = pos;
    return pos >= end && pos <= end + 1;
}

void junk(Out& o, const Chunk& c, uint64_t end)
{
    Bytes b;
    text(b, "JUNK");
    o.put(std::move(b));
    o.copy(c.at + 4, std::min(end, c.body + c.len + (c.len & 1)) - c.at - 4);
}

bool info_edit(In& in, const Chunk& c, const Edit& e, Out& o, uint64_t end)
{
    Bytes b;
    if (!in.block(c.at, c.body + c.len - c.at, b))
        return false;
    for (size_t q = 12; q + 8 <= b.size();) {
        size_t n = le32(&b[q + 4]), room = n + (n & 1);
        if (n > b.size() - q - 8)
            break;
        std::string id((const char*)&b[q], 4);
        uint16_t f = id == "INAM" ? kEditTitle : id == "IART" ? kEditArtist : id == "IPRD" ? kEditAlbum : id == "IGNR" ? kEditGenre
                     : id == "ICRD" ? kEditDate : id == "ITRK" || id == "IPRT" ? kEditTrack : 0;
        if (f && e.on(f)) {
            std::string v = e.value(f);
            if (v.empty() || v.size() + 1 > n) {
                memcpy(&b[q], "JUNK", 4);
            } else {
                std::fill_n(b.begin() + (long)q + 8, n, (uint8_t)0);
                std::copy(v.begin(), v.end(), b.begin() + (long)q + 8);
            }
        }
        q += 8 + room;
    }
    o.put(std::move(b));
    o.copy(c.body + c.len, std::min(end, c.body + c.len + (c.len & 1)) - c.body - c.len);
    return true;
}

bool diin_edit(In& in, const Chunk& c, const Edit& e, Out& o, uint64_t end)
{
    Bytes b;
    if (!in.block(c.at, c.body + c.len - c.at, b))
        return false;
    for (size_t q = 12; q + 12 <= b.size();) {
        uint64_t n = be64(&b[q + 4]);
        if (n > b.size() - q - 12)
            break;
        if ((e.on(kEditTitle) && !memcmp(&b[q], "DITI", 4)) || (e.on(kEditArtist) && !memcmp(&b[q], "DIAR", 4)))
            memcpy(&b[q], "JUNK", 4);
        q += 12 + (size_t)(n + (n & 1));
    }
    o.put(std::move(b));
    o.copy(c.body + c.len, std::min(end, c.body + c.len + (c.len & 1)) - c.body - c.len);
    return true;
}

TagResult chunked(In& in, const Edit& e, Out& o, const ChunkForm& f, uint64_t end)
{
    std::vector<Chunk> l;
    uint64_t stop = 0;
    if (!chunks(in, f, end, l, stop))
        return TagResult::NoPlace;
    auto id3 = [&](const Chunk& c) { return c.id == "ID3 " || (f.head == 8 && c.id == "id3 "); };
    const Chunk* main = nullptr;
    for (const Chunk& c : l)
        if (!main && id3(c))
            main = &c;
    IdTag t;
    if (main && (!id3_open(in, main->body, e, t) || t.total > main->len))
        return TagResult::NoPlace;
    Out body = id3_body(t, main ? e : e.whole());
    bool fits = main && 10 + body.pos <= main->len, last = main && main == &l.back() && end == in.size;
    Out rest;
    const Edit w = fits ? e : e.whole();
    if (main && !fits)
        body = id3_body(t, id3_fill(t, e));
    uint64_t need = 10 + body.pos;
    for (const Chunk& c : l) {
        if (&c == main) {
            if (fits) {
                rest.copy(c.at, c.body - c.at);
                if (!id3_put(rest, t, body, c.len))
                    return TagResult::NoPlace;
                rest.copy(c.body + c.len, std::min(end, c.body + c.len + (c.len & 1)) - c.body - c.len);
            } else if (!last) {
                junk(rest, c, end);
            }
        } else if (id3(c)) {
            IdTag x;
            rest.copy(c.at, c.body - c.at);
            if (!id3_open(in, c.body, e, x) || x.total > c.len || !id3_shrink(in, rest, c.body, x.total, w))
                return TagResult::NoPlace;
            rest.copy(c.body + x.total, std::min(end, c.body + c.len + (c.len & 1)) - c.body - x.total);
        } else if (c.id == "LIST" && !f.big && c.len >= 4 && c.len <= kBlockCap) {
            uint8_t k[4];
            if (!in.get(c.body, k, 4))
                return TagResult::NoPlace;
            if (memcmp(k, "INFO", 4) != 0)
                rest.copy(c.at, std::min(end, c.body + c.len + (c.len & 1)) - c.at);
            else if (!info_edit(in, c, w, rest, end))
                return TagResult::NoPlace;
        } else if (c.id == "DIIN") {
            if (!diin_edit(in, c, w, rest, end))
                return TagResult::NoPlace;
        } else if (f.big && f.head == 8 && ((w.on(kEditTitle) && c.id == "NAME") || (w.on(kEditArtist) && c.id == "AUTH"))) {
            junk(rest, c, end);
        } else {
            rest.copy(c.at, std::min(end, c.body + c.len + (c.len & 1)) - c.at);
        }
    }
    if (!fits && (main || body.pos)) {
        if (end != in.size)
            return TagResult::NoPlace;
        if (!last && stop > end)
            rest.zero(1);
        uint64_t n = need + kChunkPad;
        n += n & 1;
        Bytes h;
        text(h, main ? std::string_view(main->id) : std::string_view(f.id3));
        num(h, n, f.head - 4, f.big);
        rest.put(std::move(h));
        if (!id3_put(rest, t, body, n))
            return TagResult::NoPlace;
    }
    uint64_t total = f.first + rest.pos + (in.size - end), form = total - (in.size - end) - (uint64_t)f.head;
    if (f.head == 8 && form > 0xFFFFFFFFu)
        return TagResult::NoPlace;
    o.copy(0, 4);
    if (form == end - (uint64_t)f.head) {
        o.copy(4, (uint64_t)f.head - 4);
    } else {
        Bytes h;
        num(h, form, f.head - 4, f.big);
        o.put(std::move(h));
    }
    o.copy((uint64_t)f.head, f.first - (uint64_t)f.head);
    o.add(rest);
    o.copy(end, in.size - end);
    return TagResult::Ok;
}

TagResult dsf(In& in, const Edit& e, Out& o)
{
    uint8_t h[28];
    if (!in.get(0, h, sizeof h) || memcmp(h, "DSD ", 4) != 0)
        return TagResult::NoPlace;
    uint64_t at = le64(h + 20);
    IdTag t;
    if (at && (!id3_open(in, at, e, t) || at + t.total > in.size))
        return TagResult::NoPlace;
    Out body = id3_body(t, at ? e : e.whole());
    uint64_t need = 10 + body.pos, from = at ? at : in.size;
    bool fits = at && need <= t.total, last = at && at + t.total == in.size;
    if (!at && !body.pos) {
        o.copy(0, in.size);
        return TagResult::Ok;
    }
    uint64_t place = fits || last ? at : in.size, room = fits ? t.total : need + kChunkPad;
    uint64_t total = fits ? in.size : place + room;
    o.copy(0, 12);
    if (total != in.size || place != at) {
        Bytes b;
        num(b, total, 8, false);
        num(b, place, 8, false);
        o.put(std::move(b));
    } else {
        o.copy(12, 16);
    }
    o.copy(28, place - 28);
    if (!id3_put(o, t, body, room))
        return TagResult::NoPlace;
    if (fits)
        o.copy(from + t.total, in.size - from - t.total);
    return TagResult::Ok;
}

TagResult caf(In& in, const Edit& e, Out& o, bool& moves)
{
    uint64_t pos = 8, data = 0, stop = in.size;
    bool open = false;
    Chunk info;
    std::vector<Chunk> also;
    for (int k = 0; pos + 12 <= in.size; k++) {
        uint8_t h[12];
        if (k > 1024 || !in.get(pos, h, 12))
            return TagResult::NoPlace;
        Chunk c;
        c.id.assign((const char*)h, 4);
        c.at = pos;
        c.body = pos + 12;
        int64_t n = (int64_t)be64(h + 4);
        open = n == -1;
        c.len = open ? in.size - c.body : (uint64_t)n;
        if (n < -1 || c.len > in.size - c.body)
            return TagResult::NoPlace;
        if (c.id == "data")
            data = c.at;
        else if (c.id == "info")
            (info.at ? also.emplace_back() : info) = c;
        pos = c.body + c.len;
        if (open)
            break;
    }
    if (pos != stop || !data || !also.empty())
        return TagResult::NoPlace;
    std::vector<std::string> kv;
    if (info.at) {
        Bytes b;
        if (!in.block(info.body, info.len, b) || b.size() < 4)
            return TagResult::NoPlace;
        uint32_t count = be32(b.data());
        size_t q = 4;
        for (uint32_t i = 0; i < count; i++) {
            std::string s[2];
            for (std::string& x : s) {
                size_t n = q < b.size() ? strnlen((const char*)&b[q], b.size() - q) : 0;
                if (q + n >= b.size())
                    return TagResult::NoPlace;
                x.assign((const char*)&b[q], n);
                q += n + 1;
            }
            if (!ape_masked(e, upper(s[0]))) {
                kv.push_back(s[0]);
                kv.push_back(s[1]);
            }
        }
    }
    static const struct {
        uint16_t f;
        const char* k;
    } kKeys[] = {{kEditTitle, "title"}, {kEditArtist, "artist"}, {kEditAlbum, "album"}, {kEditAlbumArtist, "album artist"},
                 {kEditTrack, "track number"}, {kEditDisc, "discnumber"}, {kEditDate, "recorded date"}, {kEditGenre, "genre"}};
    for (const auto& k : kKeys)
        if (e.on(k.f) && !e.value(k.f).empty()) {
            kv.push_back(k.k);
            kv.push_back(e.value(k.f));
        }
    Bytes b;
    num(b, kv.size() / 2, 4, true);
    for (const std::string& s : kv) {
        text(b, s);
        b.push_back(0);
    }
    bool fits = info.at && b.size() <= info.len, last = info.at && info.body + info.len == in.size;
    if (kv.size() || fits)
        b.resize(fits ? (size_t)info.len : b.size() + kChunkPad);
    Out n;
    Bytes h;
    text(h, "info");
    num(h, b.size(), 8, true);
    h.insert(h.end(), b.begin(), b.end());
    n.put(std::move(h));
    uint64_t place = fits || last ? info.at : open ? data : in.size, at = 0;
    if (info.at && place != info.at && info.at < place) {
        o.copy(0, info.at);
        Bytes f;
        text(f, "free");
        o.put(std::move(f));
        at = info.at + 4;
    }
    o.copy(at, place - at);
    o.add(n);
    if (fits || last)
        place = info.body + info.len;
    moves = open && !fits && place < in.size;
    o.copy(place, in.size - place);
    return TagResult::Ok;
}

struct Page {
    uint64_t at = 0, len = 0;
    uint8_t head[27 + 255];
    size_t hn = 0;
};

bool page_at(In& in, uint64_t at, Page& p)
{
    if (!in.get(at, p.head, 27) || memcmp(p.head, "OggS", 4) != 0 || !in.get(at + 27, p.head + 27, p.head[26]))
        return false;
    p.at = at;
    p.hn = 27 + (size_t)p.head[26];
    p.len = p.hn;
    for (size_t i = 27; i < p.hn; i++)
        p.len += p.head[i];
    return at + p.len <= in.size;
}

void page_seal(Bytes& page)
{
    std::fill_n(page.begin() + 22, 4, (uint8_t)0);
    uint32_t c = ogg_crc(page.data(), page.size());
    for (int i = 0; i < 4; i++)
        page[22 + (size_t)i] = (uint8_t)(c >> 8 * i);
}

bool page_good(Bytes g)
{
    uint32_t c = le32(&g[22]);
    std::fill_n(g.begin() + 22, 4, (uint8_t)0);
    return ogg_crc(g.data(), g.size()) == c;
}

TagResult ogg(In& in, const Edit& e, Out& o, bool& moves)
{
    Page p;
    Bytes first;
    if (!page_at(in, 0, p) || !in.block(p.hn, p.len - p.hn, first) || first.size() < 16)
        return TagResult::NoPlace;
    bool opus = first.size() >= 19 && memcmp(first.data(), "OpusHead", 8) == 0;
    if (!opus && memcmp(first.data(), "\x01vorbis", 7) != 0)
        return TagResult::NoPlace;
    uint32_t serial = le32(p.head + 14);
    std::vector<Bytes> packets(1);
    size_t want = opus ? 1 : 2, old = 0;
    uint64_t pos = p.len;
    while (packets.size() <= want) {
        if (!page_at(in, pos, p) || le32(p.head + 14) != serial || pos > 64u << 20)
            return TagResult::NoPlace;
        Bytes body;
        if (!in.block(pos, p.len, body) || !page_good(body) || packets.back().size() > kPacketCap)
            return TagResult::NoPlace;
        size_t q = p.hn;
        for (size_t i = 27; i < p.hn; i++) {
            if (packets.size() > want)
                return TagResult::NoPlace;
            packets.back().insert(packets.back().end(), body.begin() + (long)q, body.begin() + (long)(q + p.head[i]));
            q += p.head[i];
            if (p.head[i] < 255)
                packets.emplace_back();
        }
        pos += p.len;
        old++;
    }
    packets.pop_back();
    const char* magic = opus ? "OpusTags" : "\x03vorbis";
    size_t ml = opus ? 8 : 7;
    Comments c;
    if (packets[0].size() < ml || memcmp(packets[0].data(), magic, ml) != 0 || !comments_open(packets[0], ml, c))
        return TagResult::NoPlace;
    size_t was = packets[0].size();
    Bytes().swap(packets[0]);
    comments_edit(c, e);
    Bytes data = comments_bytes(c, was + 65536);
    data.insert(data.begin(), magic, magic + ml);
    if (opus) {
        if (!c.rest.empty() && (c.rest[0] & 1))
            data.insert(data.end(), c.rest.begin(), c.rest.end());
    } else {
        data.push_back(1);
    }
    c = {};
    if (data.size() != was)
        data.resize(data.size() < was ? was : data.size() + kChunkPad);
    std::vector<uint8_t> laces(data.size() / 255, 255);
    laces.push_back((uint8_t)(data.size() % 255));
    for (size_t k = 1; k < packets.size(); k++) {
        laces.insert(laces.end(), packets[k].size() / 255, 255);
        laces.push_back((uint8_t)(packets[k].size() % 255));
        data.insert(data.end(), packets[k].begin(), packets[k].end());
    }
    size_t count = std::max(old, (laces.size() + 254) / 255);
    if (count > laces.size())
        return TagResult::NoPlace;
    Page head;
    if (!page_at(in, 0, head))
        return TagResult::NoPlace;
    o.copy(0, head.len);
    size_t l = 0, q = 0;
    for (size_t k = 0; k < count; k++) {
        size_t n = std::min<size_t>(255, laces.size() - l - (count - k - 1));
        Bytes g;
        g.reserve(27 + 255 + 65025);
        text(g, "OggS");
        g.push_back(0);
        g.push_back(l && laces[l - 1] == 255 ? 1 : 0);
        bool ends = std::any_of(laces.begin() + (long)l, laces.begin() + (long)(l + n), [](uint8_t x) { return x < 255; });
        num(g, ends ? 0 : UINT64_MAX, 8, false);
        num(g, serial, 4, false);
        num(g, k + 1, 4, false);
        num(g, 0, 4, false);
        g.push_back((uint8_t)n);
        size_t size = 0;
        for (size_t i = 0; i < n; i++) {
            g.push_back(laces[l + i]);
            size += laces[l + i];
        }
        g.insert(g.end(), data.begin() + (long)q, data.begin() + (long)(q + size));
        page_seal(g);
        o.put(std::move(g));
        l += n;
        q += size;
    }
    moves = o.pos != pos;
    if (count == old) {
        o.copy(pos, in.size - pos);
        return TagResult::Ok;
    }
    while (pos < in.size) {
        if (!page_at(in, pos, p) || p.len > kBlockCap)
            return TagResult::NoPlace;
        if (le32(p.head + 14) != serial) {
            o.copy(pos, in.size - pos);
            break;
        }
        Bytes g;
        if (!in.block(pos, p.len, g) || !page_good(g))
            return TagResult::NoPlace;
        uint32_t seq = le32(&g[18]) + (uint32_t)(count - old);
        for (int i = 0; i < 4; i++)
            g[18 + (size_t)i] = (uint8_t)(seq >> 8 * i);
        page_seal(g);
        o.put(Bytes(g.begin(), g.begin() + (long)p.hn));
        o.copy(pos + p.hn, p.len - p.hn);
        pos += p.len;
    }
    return TagResult::Ok;
}

bool kept(In& in, const TagPiece& p, uint64_t pos)
{
    if (p.copy)
        return p.off == pos;
    if (pos > in.size || p.len > in.size - pos)
        return false;
    Bytes b((size_t)std::min<uint64_t>(p.len, kPiece));
    for (uint64_t at = 0; at < p.len; at += b.size()) {
        size_t n = (size_t)std::min<uint64_t>(b.size(), p.len - at);
        if (!in.get(pos + at, b.data(), n) ||
            (p.bytes.empty() ? std::any_of(b.data(), b.data() + n, [](uint8_t c) { return c; })
                             : memcmp(b.data(), p.bytes.data() + at, n) != 0))
            return false;
    }
    return true;
}

void ranges_of(In& in, const Out& o, TagWrite& w)
{
    uint64_t pos = 0;
    for (const TagPiece& p : o.pieces) {
        if (!kept(in, p, pos)) {
            if (!w.ranges.empty() && w.ranges.back().at + w.ranges.back().len == pos)
                w.ranges.back().len += p.len;
            else
                w.ranges.push_back({pos, p.len});
        }
        pos += p.len;
    }
    w.size = pos;
    if (w.ranges.empty() && w.size != in.size)
        w.ranges.push_back({pos, 0});
}

class Patched : public fa::Source {
public:
    Patched(int fd, uint64_t size, const TagWrite& w) : fd_(fd), old_(size), w_(w) {}
    int64_t read(void* dst, int64_t n) override
    {
        int64_t k = pread(dst, n, pos_);
        pos_ += std::max<int64_t>(k, 0);
        return k;
    }
    bool seek(int64_t pos) override
    {
        pos_ = pos;
        return true;
    }
    int64_t tell() const override { return pos_; }
    int64_t size() const override { return (int64_t)w_.size; }
    int64_t pread(void* dst, int64_t n, int64_t off) override
    {
        return tag_bytes(fd_, old_, w_, (uint64_t)off, dst, (size_t)n) ? n : -1;
    }

private:
    int fd_;
    uint64_t old_;
    const TagWrite& w_;
    int64_t pos_ = 0;
};

std::string year(const std::string& s) { return std::to_string(parse_year(s)); }

}

RawTags tag_clean(const RawTags& in)
{
    RawTags w = in;
    for (auto m : {&RawTags::title, &RawTags::artist, &RawTags::album, &RawTags::album_artist, &RawTags::genre, &RawTags::date,
                   &RawTags::track, &RawTags::tracks, &RawTags::disc, &RawTags::discs}) {
        std::string& s = w.*m;
        s.erase(std::remove_if(s.begin(), s.end(), [](char c) { return (unsigned char)c < 0x20 || c == 0x7F; }), s.end());
        s = trim(s);
    }
    std::string joined;
    for (const std::string& a : Edit{w, 0, false}.artists())
        joined += (joined.empty() ? "" : "; ") + a;
    w.artist = joined;
    return w;
}

uint16_t tag_changes(const RawTags& a, const RawTags& b)
{
    return (uint16_t)((a.title != b.title ? kEditTitle : 0) | (a.artist != b.artist ? kEditArtist : 0) |
                      (a.album != b.album ? kEditAlbum : 0) | (a.album_artist != b.album_artist ? kEditAlbumArtist : 0) |
                      (a.genre != b.genre ? kEditGenre : 0) | (a.date != b.date ? kEditDate : 0) |
                      (a.track != b.track || a.tracks != b.tracks ? kEditTrack : 0) |
                      (a.disc != b.disc || a.discs != b.discs ? kEditDisc : 0));
}

TagResult tag_write(int fd, uint64_t size, Format f, const RawTags& want, uint16_t set, bool drop_artist_id, TagWrite& w)
{
    In in{fd, size};
    Out o;
    Edit e{want, set, drop_artist_id};
    w = {};
    TagResult r = TagResult::NoPlace;
    uint8_t h[16] = {};
    switch (f) {
    case Format::Flac:
        r = flac(in, e, o, w.moves);
        break;
    case Format::Mp3:
        r = mp3(in, e, o, w.moves);
        break;
    case Format::Mp4:
        r = mp4(in, e, o, w.moves);
        break;
    case Format::Wav:
        if (in.get(0, h, 12) && !memcmp(h, "RIFF", 4))
            r = chunked(in, e, o, {8, false, 12, "id3 "}, size);
        break;
    case Format::Aiff:
        if (in.get(0, h, 12) && !memcmp(h, "FORM", 4))
            r = chunked(in, e, o, {8, true, 12, "ID3 "}, size);
        break;
    case Format::Dff:
        if (in.get(0, h, 16) && !memcmp(h, "FRM8", 4))
            r = chunked(in, e, o, {12, true, 16, "ID3 "}, std::min<uint64_t>(12 + be64(h + 4), size));
        break;
    case Format::Caf:
        r = caf(in, e, o, w.moves);
        break;
    case Format::Ape:
    case Format::WavPack:
        r = ape(in, e, o);
        break;
    case Format::Dsf:
        r = dsf(in, e, o);
        break;
    case Format::Ogg:
        r = ogg(in, e, o, w.moves);
        break;
    case Format::None:
        break;
    }
    if (r == TagResult::Ok && !in.failed)
        ranges_of(in, o, w);
    if (in.failed)
        return TagResult::Unread;
    if (r != TagResult::Ok)
        return r;
    w.pieces = std::move(o.pieces);
    return w.ranges.empty() ? TagResult::Same : TagResult::Ok;
}

bool tag_bytes(int fd, uint64_t size, const TagWrite& w, uint64_t off, void* dst, size_t n)
{
    In in{fd, size};
    uint8_t* d = (uint8_t*)dst;
    if (off > w.size || n > w.size - off)
        return false;
    uint64_t pos = 0;
    for (const TagPiece& p : w.pieces) {
        if (!n)
            break;
        if (off < pos + p.len) {
            uint64_t at = off - pos;
            size_t k = (size_t)std::min<uint64_t>(n, p.len - at);
            if (!p.copy && p.bytes.empty())
                memset(d, 0, k);
            else if (!p.copy)
                memcpy(d, p.bytes.data() + at, k);
            else if (!in.get(p.off + at, d, k))
                return false;
            d += k;
            off += k;
            n -= k;
        }
        pos += p.len;
    }
    return !n;
}

bool tag_holds(int fd, uint64_t size, Format f, const TagWrite& w, const RawTags& want, bool drop_artist_id)
{
    Patched src(fd, size, w);
    TagWrite plain;
    plain.pieces.push_back({true, 0, size, {}});
    plain.size = size;
    Patched old(fd, size, plain);
    Tags was, now;
    RawTags raw, before;
    now.raw = &raw;
    was.raw = &before;
    std::vector<uint8_t> art(kPiece), found(kPiece);
    if (!read_tags(old, size, f, was, nullptr) || !read_tags(src, w.size, f, now, nullptr))
        return false;
    auto number = [](const std::string& s) { return atoi(s.c_str()); };
    const RawTags got = tag_clean(raw), ask = tag_clean(want);
    if (got.title != ask.title || got.artist != ask.artist || got.album != ask.album || got.album_artist != ask.album_artist ||
        got.genre != ask.genre || year(got.date) != year(ask.date) || number(got.track) != number(ask.track) ||
        number(got.tracks) != number(ask.tracks) || number(got.disc) != number(ask.disc) || number(got.discs) != number(ask.discs))
        return false;
    auto no_name = [](const RawTags& t) { return (t.title + t.artist + t.album + t.album_artist).empty(); };
    In lead{fd, size};
    bool nameless = f == Format::Flac && (no_name(ask) || no_name(tag_clean(before))) && id3_size(lead, 0);
    if (was.codec != now.codec || was.rate != now.rate || was.depth != now.depth || was.channels != now.channels ||
        was.cue_block != now.cue_block || was.art.kind != now.art.kind || was.art.len != now.art.len)
        return false;
    if (!nameless &&
        (was.track_gain != now.track_gain || was.album_gain != now.album_gain || was.track_peak != now.track_peak ||
         was.album_peak != now.album_peak || was.cue_text != now.cue_text || was.compilation != now.compilation ||
         (was.mbids != now.mbids && !(drop_artist_id && now.mbids.empty())) ||
         !std::equal(was.chapters.begin(), was.chapters.end(), now.chapters.begin(), now.chapters.end(),
                     [](const Chapter& a, const Chapter& b) { return a.start_ms == b.start_ms && a.title == b.title; })))
        return false;
    std::string code[2];
    if (read_lyrics(old, size, f, &code[0]) != read_lyrics(src, w.size, f, &code[1]) || code[0] != code[1])
        return false;
    if (was.art.kind == ArtKind::Ogg)
        return true;
    for (uint32_t at = 0; at < was.art.len;) {
        size_t n = std::min<size_t>(kPiece, was.art.len - at);
        In in{fd, size};
        if (!in.get(was.art.off + at, art.data(), n) || !tag_bytes(fd, size, w, now.art.off + at, found.data(), n) ||
            memcmp(art.data(), found.data(), n) != 0)
            return false;
        at += (uint32_t)n;
    }
    return true;
}

}
