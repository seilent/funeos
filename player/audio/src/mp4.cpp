#include "mp4.h"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <iterator>

namespace fa {

namespace {

constexpr uint64_t kSmallBox = 64u << 10;
constexpr uint32_t kPointEvery = 4096;
constexpr size_t kPointBytes = 128u << 10;
constexpr int kMaxDepth = 32;
constexpr uint32_t kMaxRuns = 16u << 20;
constexpr size_t kPiece = 64u << 10;
constexpr size_t kBack = 64;
constexpr uint64_t kWalkMax = 16u << 20;

std::atomic<uint32_t> g_stream_kb{fd::board::kStreamMoovKb};

uint32_t be16(const uint8_t* p)
{
    return uint32_t(p[0]) << 8 | p[1];
}

uint32_t be32(const uint8_t* p)
{
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

uint64_t be64(const uint8_t* p)
{
    return uint64_t(be32(p)) << 32 | be32(p + 4);
}

uint64_t sat_add(uint64_t a, uint64_t b)
{
    return a > UINT64_MAX - b ? UINT64_MAX : a + b;
}

struct Box {
    uint32_t type;
    const uint8_t* body;
    uint64_t size;
};

bool next_box(const uint8_t*& p, const uint8_t* end, Box& b)
{
    if (end - p < 8)
        return false;
    uint64_t size = be32(p);
    b.type = be32(p + 4);
    uint32_t hdr = 8;
    if (size == 1) {
        if (end - p < 16)
            return false;
        size = be64(p + 8);
        hdr = 16;
    } else if (size == 0) {
        size = uint64_t(end - p);
    }
    if (size < hdr || size > uint64_t(end - p))
        return false;
    b.body = p + hdr;
    b.size = size - hdr;
    p += size;
    return true;
}

struct Entries {
    Mp4Info& info;

    void descriptors(const uint8_t* p, const uint8_t* end)
    {
        while (end - p >= 2) {
            uint8_t tag = *p++;
            uint32_t len = 0;
            for (int i = 0; i < 4 && p < end; i++) {
                uint8_t c = *p++;
                len = len << 7 | (c & 0x7f);
                if (!(c & 0x80))
                    break;
            }
            if (len > uint32_t(end - p))
                return;
            const uint8_t* body = p;
            p += len;
            if (tag == 3) {
                if (len < 3)
                    return;
                uint8_t flags = body[2];
                const uint8_t* q = body + 3;
                if (flags & 0x80)
                    q += 2;
                if (flags & 0x40 && q < p)
                    q += 1 + *q;
                if (flags & 0x20)
                    q += 2;
                if (q <= p)
                    descriptors(q, p);
            } else if (tag == 4) {
                if (len >= 13)
                    descriptors(body + 13, p);
            } else if (tag == 5) {
                info.config.assign(body, body + len);
            }
        }
    }

    void sample_entry(const Box& b)
    {
        if (b.size < 28)
            return;
        const uint8_t* p = b.body;
        uint32_t version = be16(p + 8);
        info.codec = b.type;
        uint64_t skip = 28 + (version == 1 ? 16 : version == 2 ? 36 : 0);
        if (skip > b.size)
            return;
        children(b.body + skip, b.body + b.size, true);
    }

    void children(const uint8_t* p, const uint8_t* end, bool entry_children = false)
    {
        Box b;
        while (next_box(p, end, b))
            box(b, entry_children);
    }

    void box(const Box& b, bool entry_children)
    {
        const uint8_t* p = b.body;
        uint64_t n = b.size;
        switch (b.type) {
        case fourcc("wave"):
            children(p, p + n, entry_children);
            return;
        case fourcc("mp4a"):
        case fourcc("alac"):
            if (entry_children && b.type == fourcc("alac")) {
                info.config.assign(p - 8, p + n);
                return;
            }
            if (!info.codec)
                sample_entry(b);
            return;
        case fourcc("esds"):
            if (n > 4)
                descriptors(p + 4, p + n);
            return;
        default:
            return;
        }
    }
};

struct Io {
    Source* src = nullptr;
    bool forward = false;
    bool capped = false;
    std::vector<uint8_t> last, spare;
    uint64_t last_at = 0, walked = 0;

    bool advance()
    {
        if (walked >= kWalkMax) {
            capped = true;
            return false;
        }
        uint64_t end = last_at + last.size();
        size_t keep = std::min(last.size(), kBack);
        spare.resize(keep + kPiece);
        if (keep)
            memcpy(spare.data(), last.data() + (last.size() - keep), keep);
        if (end > uint64_t(INT64_MAX))
            return false;
        int64_t got = src->pread(spare.data() + keep, int64_t(kPiece), int64_t(end));
        if (got <= 0)
            return false;
        walked += uint64_t(got);
        spare.resize(keep + size_t(got));
        last.swap(spare);
        last_at = end - keep;
        return true;
    }
    bool get(uint64_t off, void* dst, uint64_t n)
    {
        if (!forward)
            return n <= uint64_t(INT64_MAX) && off <= uint64_t(INT64_MAX) &&
                   src->pread(dst, int64_t(n), int64_t(off)) == int64_t(n);
        uint8_t* out = static_cast<uint8_t*>(dst);
        if (off < last_at)
            return false;
        while (n) {
            uint64_t end = last_at + last.size();
            if (off < end) {
                uint64_t m = std::min(n, end - off);
                memcpy(out, last.data() + (off - last_at), size_t(m));
                out += m;
                off += m;
                n -= m;
            } else if (off >= end + kPiece) {
                last.clear();
                last_at = off;
            } else if (!advance()) {
                return false;
            }
        }
        return true;
    }
};

struct Parser {
    Mp4Info& info;
    Io& io;
    bool in_sound = false;
    bool done_track = false;
    bool bad = false;
    bool too_large = false;
    bool side = false;
    uint64_t table_bytes = 0;
    int64_t elst_media_time = -1;
    uint64_t elst_dur = 0;
    bool elst = false;
    int depth = 0;

    Parser(Mp4Info& i, Io& o) : info(i), io(o) {}

    bool head(uint64_t pos, uint64_t end, uint32_t& type, uint64_t& body, uint64_t& stop)
    {
        if (too_large || end < pos || end - pos < 8)
            return false;
        uint8_t h[16];
        uint64_t want = std::min<uint64_t>(16, end - pos);
        if (!io.get(pos, h, want)) {
            bad = true;
            return false;
        }
        uint64_t size = be32(h);
        type = be32(h + 4);
        uint32_t hdr = 8;
        if (size == 1) {
            if (want < 16)
                return false;
            size = be64(h + 8);
            hdr = 16;
        } else if (size == 0) {
            size = end - pos;
        }
        if (size < hdr || size > end - pos)
            return false;
        body = pos + hdr;
        stop = pos + size;
        return true;
    }

    bool small(uint64_t body, uint64_t stop, std::vector<uint8_t>& out)
    {
        out.resize(size_t(std::min(stop - body, kSmallBox)));
        if (io.get(body, out.data(), out.size()))
            return true;
        bad = true;
        return false;
    }

    void children(uint64_t pos, uint64_t end)
    {
        if (depth >= kMaxDepth)
            return;
        depth++;
        uint32_t type;
        uint64_t body, stop;
        while (head(pos, end, type, body, stop)) {
            box(type, body, stop);
            pos = stop;
        }
        depth--;
    }

    void freeform(const std::vector<uint8_t>& v)
    {
        const uint8_t* p = v.data();
        const uint8_t* end = p + v.size();
        std::string name;
        std::string value;
        Box c;
        while (next_box(p, end, c)) {
            if (c.type == fourcc("name") && c.size >= 4)
                name.assign(reinterpret_cast<const char*>(c.body + 4), size_t(c.size - 4));
            else if (c.type == fourcc("data") && c.size >= 8)
                value.assign(reinterpret_cast<const char*>(c.body + 8), size_t(c.size - 8));
        }
        if (name != "iTunSMPB")
            return;
        unsigned long long f[4] = {};
        const char* s = value.c_str();
        for (int i = 0; i < 4; i++) {
            char* e = nullptr;
            f[i] = strtoull(s, &e, 16);
            if (e == s)
                return;
            s = e;
        }
        info.has_smpb = true;
        info.smpb_priming = uint32_t(f[1]);
        info.smpb_padding = uint32_t(f[2]);
        info.smpb_length = f[3];
    }

    bool count_of(uint64_t body, uint64_t stop, uint32_t head_bytes, uint32_t esz, Mp4Table& t)
    {
        uint8_t h[12];
        if (stop - body < head_bytes) {
            t = Mp4Table{};
            return false;
        }
        if (!io.get(body, h, head_bytes)) {
            bad = true;
            return false;
        }
        t = Mp4Table{};
        t.at = body + head_bytes;
        t.count = be32(h + head_bytes - 4);
        if (head_bytes == 12)
            t.fixed = be32(h + 4);
        if (!t.fixed)
            t.count = uint32_t(std::min<uint64_t>(t.count, (stop - t.at) / esz));
        return true;
    }

    bool room(uint64_t bytes) const
    {
        return table_bytes + bytes <= uint64_t(g_stream_kb.load(std::memory_order_relaxed)) << 10;
    }

    bool fits(uint64_t raw, uint64_t kept)
    {
        if (info.local)
            return true;
        if (!room(raw + kept)) {
            too_large = true;
            return false;
        }
        table_bytes += kept;
        return true;
    }

    void in_file()
    {
        if (!side)
            too_large = true;
        else
            fits(0, kMp4StreamWindow);
    }

    bool read_table(const Mp4Table& t, uint32_t esz, std::vector<uint8_t>& out)
    {
        uint64_t n = uint64_t(t.count) * esz;
        if (!fits(n, 0))
            return false;
        out.resize(size_t(n));
        if (io.get(t.at, out.data(), n))
            return true;
        bad = true;
        return false;
    }

    bool runs(const Mp4Table& t, uint32_t esz, std::vector<Mp4Run>& out)
    {
        out.clear();
        if (info.local && t.count > kMp4RunsInRam)
            return true;
        std::vector<uint8_t> tmp;
        if (!read_table(t, esz, tmp) || !fits(tmp.size(), uint64_t(t.count) * sizeof(Mp4Run)))
            return false;
        const uint8_t* p = tmp.data();
        out.resize(t.count);
        for (uint32_t i = 0; i < t.count; i++)
            out[i] = Mp4Run{be32(p + size_t(i) * esz), be32(p + size_t(i) * esz + 4)};
        return true;
    }

    void table(uint32_t type, uint64_t body, uint64_t stop)
    {
        switch (type) {
        case fourcc("stts"):
            if (!count_of(body, stop, 8, 8, info.stts) || !runs(info.stts, 8, info.stts_runs))
                return;
            info.total = 0;
            for (const Mp4Run& r : info.stts_runs)
                info.total = sat_add(info.total, uint64_t(r.a) * r.b);
            return;
        case fourcc("stsc"):
            if (count_of(body, stop, 8, 12, info.stsc) && runs(info.stsc, 12, info.stsc_runs))
                for (Mp4Run& r : info.stsc_runs)
                    r.a = std::max<uint32_t>(r.a, 1);
            return;
        case fourcc("stsz"): {
            if (!count_of(body, stop, 12, 4, info.stsz))
                return;
            info.sizes16.clear();
            info.sizes32.clear();
            if (info.local || info.stsz.fixed)
                return;
            if (!room(uint64_t(info.stsz.count) * 4)) {
                in_file();
                return;
            }
            std::vector<uint8_t> tmp;
            if (!read_table(info.stsz, 4, tmp))
                return;
            const uint8_t* p = tmp.data();
            uint32_t top = 0;
            for (uint32_t i = 0; i < info.stsz.count; i++)
                top = std::max(top, be32(p + size_t(i) * 4));
            uint64_t kept = uint64_t(info.stsz.count) * (top <= UINT16_MAX ? 2 : 4);
            if (!room(tmp.size() + kept)) {
                in_file();
                return;
            }
            fits(tmp.size(), kept);
            if (top <= UINT16_MAX)
                info.sizes16.resize(info.stsz.count);
            else
                info.sizes32.resize(info.stsz.count);
            for (uint32_t i = 0; i < info.stsz.count; i++) {
                uint32_t v = be32(p + size_t(i) * 4);
                if (top <= UINT16_MAX)
                    info.sizes16[i] = uint16_t(v);
                else
                    info.sizes32[i] = v;
            }
            return;
        }
        case fourcc("stco"):
        case fourcc("co64"): {
            bool wide = type == fourcc("co64");
            if (!count_of(body, stop, 8, wide ? 8 : 4, info.chunks))
                return;
            info.chunks.wide = wide;
            info.chunks32.clear();
            info.chunks64.clear();
            if (info.local)
                return;
            if (!room(uint64_t(info.chunks.count) * (wide ? 8 : 4))) {
                in_file();
                return;
            }
            std::vector<uint8_t> tmp;
            if (!read_table(info.chunks, wide ? 8 : 4, tmp))
                return;
            const uint8_t* p = tmp.data();
            uint64_t top = 0;
            for (uint32_t i = 0; i < info.chunks.count; i++)
                top = std::max(top, wide ? be64(p + size_t(i) * 8) : be32(p + size_t(i) * 4));
            uint64_t kept = uint64_t(info.chunks.count) * (top <= UINT32_MAX ? 4 : 8);
            if (!room(tmp.size() + kept)) {
                in_file();
                return;
            }
            fits(tmp.size(), kept);
            if (top <= UINT32_MAX)
                info.chunks32.resize(info.chunks.count);
            else
                info.chunks64.resize(info.chunks.count);
            for (uint32_t i = 0; i < info.chunks.count; i++) {
                uint64_t v = wide ? be64(p + size_t(i) * 8) : be32(p + size_t(i) * 4);
                if (top <= UINT32_MAX)
                    info.chunks32[i] = uint32_t(v);
                else
                    info.chunks64[i] = v;
            }
            return;
        }
        default:
            return;
        }
    }

    void box(uint32_t type, uint64_t body, uint64_t stop)
    {
        uint64_t n = stop - body;
        std::vector<uint8_t> v;
        switch (type) {
        case fourcc("moov"):
        case fourcc("mdia"):
        case fourcc("minf"):
        case fourcc("stbl"):
        case fourcc("edts"):
        case fourcc("udta"):
        case fourcc("ilst"):
            children(body, stop);
            return;
        case fourcc("trak"): {
            if (done_track)
                return;
            in_sound = false;
            elst = false;
            elst_media_time = -1;
            elst_dur = 0;
            children(body, stop);
            if (in_sound) {
                done_track = true;
                info.has_elst = elst;
                info.elst_media_time = elst_media_time;
                info.elst_duration = elst_dur;
            }
            return;
        }
        case fourcc("meta"): {
            uint8_t h[12];
            uint64_t skip = 0;
            if (n >= 12) {
                if (!io.get(body, h, 12)) {
                    bad = true;
                    return;
                }
                if (be32(h + 4) != fourcc("hdlr"))
                    skip = 4;
            }
            children(body + skip, stop);
            return;
        }
        case fourcc("----"):
            if (small(body, stop, v))
                freeform(v);
            return;
        case fourcc("mvhd"):
            if (n >= 20 && small(body, std::min(stop, body + 24), v))
                info.movie_timescale = v[0] == 1 ? (n >= 24 ? be32(&v[20]) : 0) : be32(&v[12]);
            return;
        case fourcc("mdhd"):
            if (!done_track && n >= 20 && small(body, std::min(stop, body + 32), v)) {
                info.timescale = v[0] == 1 ? (n >= 24 ? be32(&v[20]) : 0) : be32(&v[12]);
                info.duration = v[0] == 1 ? (n >= 32 ? be64(&v[24]) : 0) : be32(&v[16]);
            }
            return;
        case fourcc("hdlr"):
            if (!done_track && n >= 12 && small(body, body + 12, v) && be32(&v[8]) == fourcc("soun"))
                in_sound = true;
            return;
        case fourcc("elst"): {
            if (done_track || n < 8 || !small(body, stop, v))
                return;
            const uint8_t* p = v.data();
            uint64_t m = v.size();
            uint32_t count = be32(p + 4);
            bool v1 = p[0] == 1;
            const uint8_t* q = p + 8;
            uint32_t esz = v1 ? 20 : 12;
            for (uint32_t i = 0; i < count && q + esz <= p + m; i++, q += esz) {
                uint64_t dur = v1 ? be64(q) : be32(q);
                int64_t mt = v1 ? int64_t(be64(q + 8)) : int64_t(int32_t(be32(q + 4)));
                if (mt < 0)
                    continue;
                elst = true;
                elst_media_time = mt;
                elst_dur = dur;
                break;
            }
            return;
        }
        default:
            break;
        }
        if (done_track || !in_sound)
            return;
        if (type == fourcc("stsd")) {
            if (n >= 8 && small(body, stop, v)) {
                Entries e{info};
                e.children(v.data() + 8, v.data() + v.size());
            }
            return;
        }
        table(type, body, stop);
    }
};

}

bool mp4_parse(Source* src, Mp4Info& info, std::string& err)
{
    info = Mp4Info{};
    StreamSource* ss = dynamic_cast<StreamSource*>(src);
    info.local = !ss;
    int64_t pos = 0;
    int64_t fsize = src->size();
    int64_t moov_at = -1;
    uint64_t moov_size = 0;
    while (pos + 8 <= fsize) {
        uint8_t h[16] = {};
        if (src->pread(h, 16, pos) < 8)
            break;
        uint64_t size = be32(h);
        uint32_t type = be32(h + 4);
        uint32_t hdr = 8;
        if (size == 1) {
            size = be64(h + 8);
            hdr = 16;
        } else if (size == 0) {
            size = uint64_t(fsize - pos);
        }
        if (size < hdr || size > uint64_t(fsize - pos))
            break;
        if (type == fourcc("moov")) {
            moov_at = pos;
            moov_size = size;
            break;
        }
        pos += int64_t(size);
    }
    if (moov_at < 0) {
        err = "no moov";
        return false;
    }
    Io io;
    io.src = src;
    io.forward = !info.local;
    io.last_at = uint64_t(moov_at);
    Parser p(info, io);
    p.side = ss && ss->side_reads();
    uint32_t type;
    uint64_t body, stop;
    if (!p.head(uint64_t(moov_at), uint64_t(moov_at) + moov_size, type, body, stop)) {
        err = p.bad ? "short moov" : "bad moov";
        return false;
    }
    p.box(type, body, stop);
    if (p.too_large || io.capped) {
        ss->refuse();
        err = "moov too large";
        return false;
    }
    if (p.bad) {
        err = "short moov";
        return false;
    }
    if (!p.done_track || !info.codec) {
        err = "no audio track";
        return false;
    }
    if (info.config.empty()) {
        err = "no decoder config";
        return false;
    }
    return true;
}

void mp4_trim(const Mp4Info& info, uint64_t& skip, uint64_t& length)
{
    uint64_t total = info.total;
    skip = 0;
    length = total;
    bool use_elst = info.has_elst && (info.elst_media_time > 0 || !info.has_smpb);
    if (use_elst) {
        skip = uint64_t(info.elst_media_time);
        if (info.elst_duration && info.movie_timescale)
            length = (info.elst_duration * info.timescale + info.movie_timescale / 2) / info.movie_timescale;
        else
            length = total > skip ? total - skip : 0;
    } else if (info.has_smpb) {
        skip = info.smpb_priming;
        length = info.smpb_length;
    }
    if (skip > total)
        skip = total;
    if (length > total - skip)
        length = total - skip;
}

const uint8_t* Mp4Samples::entry(Win& w, uint32_t i)
{
    if (i >= w.count || w.buf.empty())
        return nullptr;
    if (i < w.lo || i - w.lo >= w.n) {
        uint32_t m = std::min(uint32_t(w.buf.size()) / w.esz, w.count - i);
        int64_t want = int64_t(m) * w.esz;
        Source* from = src_;
        if (side_) {
            side_->set_waiter(stream_->waiter());
            side_->clear_abort();
            from = side_.get();
        }
        if (from->pread(w.buf.data(), want, int64_t(w.base + uint64_t(i) * w.esz)) != want) {
            if (side_ && side_->aborted())
                stream_->abort();
            w.n = 0;
            return nullptr;
        }
        w.lo = i;
        w.n = m;
    }
    return w.buf.data() + size_t(i - w.lo) * w.esz;
}

bool Mp4Samples::size_of(uint32_t i, uint32_t& size)
{
    const Mp4Info& in = *info_;
    if (i >= count_)
        return false;
    if (in.stsz.fixed) {
        size = in.stsz.fixed;
    } else if (!in.sizes16.empty()) {
        size = in.sizes16[i];
    } else if (!in.sizes32.empty()) {
        size = in.sizes32[i];
    } else {
        const uint8_t* p = entry(sz_, i);
        if (!p)
            return false;
        size = be32(p);
    }
    return true;
}

bool Mp4Samples::chunk_at(uint32_t c, uint64_t& off)
{
    const Mp4Info& in = *info_;
    if (c >= chunks_)
        return false;
    if (!in.chunks32.empty()) {
        off = in.chunks32[c];
    } else if (!in.chunks64.empty()) {
        off = in.chunks64[c];
    } else {
        const uint8_t* p = entry(ch_, c);
        if (!p)
            return false;
        off = in.chunks.wide ? be64(p) : be32(p);
    }
    return true;
}

bool Mp4Samples::stts_entry(uint32_t j, Mp4Run& r)
{
    const Mp4Info& in = *info_;
    if (j >= in.stts.count)
        return false;
    if (!in.stts_runs.empty() || !in.local || in.stts.count <= kMp4RunsInRam) {
        if (j >= in.stts_runs.size())
            return false;
        r = in.stts_runs[j];
        return true;
    }
    const uint8_t* p = entry(tt_, j);
    if (!p)
        return false;
    r = Mp4Run{be32(p), be32(p + 4)};
    return true;
}

bool Mp4Samples::stsc_entry(uint32_t j, Mp4Run& r)
{
    const Mp4Info& in = *info_;
    if (j >= in.stsc.count)
        return false;
    if (!in.stsc_runs.empty() || !in.local || in.stsc.count <= kMp4RunsInRam) {
        if (j >= in.stsc_runs.size())
            return false;
        r = in.stsc_runs[j];
        return true;
    }
    const uint8_t* p = entry(sc_, j);
    if (!p)
        return false;
    r = Mp4Run{std::max<uint32_t>(be32(p), 1), be32(p + 4)};
    return true;
}

size_t Mp4Samples::point_bytes() const
{
    return pts_->stts.size() * 16 + pts_->stsc.size() * 4 + pts_->big.size() * 16;
}

void Mp4Samples::keep_point(uint32_t idx, uint64_t off)
{
    auto& big = pts_->big;
    auto it = std::lower_bound(big.begin(), big.end(), std::make_pair(idx, uint64_t(0)));
    if ((it != big.end() && it->first == idx) || point_bytes() >= kPointBytes)
        return;
    big.insert(it, {idx, off});
}

bool Mp4Samples::open(Source* src, const Mp4Info& info, Mp4Points* pts, std::string& err)
{
    src_ = src;
    stream_ = dynamic_cast<StreamSource*>(src);
    side_.reset();
    info_ = &info;
    pts_ = pts;
    count_ = info.stsz.count;
    bool sizes_in = !info.sizes16.empty() || !info.sizes32.empty();
    bool chunks_in = !info.chunks32.empty() || !info.chunks64.empty();
    chunks_ = chunks_in ? uint32_t(info.chunks32.size() + info.chunks64.size()) : info.chunks.count;
    uint32_t win = info.local ? kMp4Window : kMp4StreamWindow;
    sz_ = Win{};
    sz_.base = info.stsz.at;
    sz_.count = info.stsz.fixed ? 0 : count_;
    if (!sizes_in && sz_.count)
        sz_.buf.resize(win);
    ch_ = Win{};
    ch_.base = info.chunks.at;
    ch_.esz = info.chunks.wide ? 8 : 4;
    ch_.count = chunks_;
    if (!chunks_in && chunks_)
        ch_.buf.resize(win);
    tt_ = Win{};
    tt_.base = info.stts.at;
    tt_.esz = 8;
    tt_.count = info.stts.count;
    sc_ = Win{};
    sc_.base = info.stsc.at;
    sc_.esz = 12;
    sc_.count = info.stsc.count;
    if (info.local) {
        tt_.buf.resize(kMp4Window);
        sc_.buf.resize(kMp4Window);
    } else if (stream_ && (!sz_.buf.empty() || !ch_.buf.empty())) {
        side_ = stream_->side_reader();
    }
    if (pts_->samples != count_ || pts_->stts_n != info.stts.count || pts_->stsc_n != info.stsc.count) {
        *pts_ = Mp4Points{};
        pts_->samples = count_;
        pts_->stts_n = info.stts.count;
        pts_->stsc_n = info.stsc.count;
    }
    if (pts_->stts.empty())
        pts_->stts.push_back({0, 0});
    if (pts_->stsc.empty())
        pts_->stsc.push_back(0);
    run_first_.clear();
    if (!info.stsc_runs.empty() || !info.local || info.stsc.count <= kMp4RunsInRam) {
        uint64_t s = 0;
        run_first_.push_back(0);
        for (size_t j = 0; j < info.stsc_runs.size(); j++) {
            uint64_t a = info.stsc_runs[j].a;
            uint64_t b = j + 1 < info.stsc_runs.size() ? info.stsc_runs[j + 1].a : uint64_t(chunks_) + 1;
            if (b < a) {
                err = "bad sample table";
                return false;
            }
            b = std::min<uint64_t>(b, uint64_t(chunks_) + 1);
            s = sat_add(s, (b > a ? b - a : 0) * info.stsc_runs[j].b);
            run_first_.push_back(uint32_t(std::min<uint64_t>(s, UINT32_MAX)));
        }
        if (s < count_) {
            err = "bad sample table";
            return false;
        }
    }
    if (info.stts.count > kMaxRuns || info.stsc.count > kMaxRuns) {
        err = "bad sample table";
        return false;
    }
    if (!info.stts_runs.empty() || !info.local || info.stts.count <= kMp4RunsInRam) {
        total_ = info.total;
    } else if (info.duration) {
        total_ = info.duration;
    } else if (pts_->have_total) {
        total_ = pts_->total;
    } else {
        uint32_t j, s;
        uint64_t tm;
        if (!stts_from(UINT64_MAX, true, j, s, tm)) {
            err = "bad sample table";
            return false;
        }
        pts_->total = total_ = tm;
        pts_->have_total = true;
    }
    n_ = c_ = cs_ = ce_ = run_ = run_end_ = per_ = 0;
    off_ = 0;
    if (!info.local)
        ram_points();
    return true;
}

void Mp4Samples::ram_points()
{
    uint32_t j, s;
    uint64_t tm;
    if (!stts_from(UINT64_MAX, true, j, s, tm))
        return;
    if (!sz_.buf.empty())
        return;
    const std::vector<Mp4Run>& runs = info_->stsc_runs;
    for (size_t r = 0; r < runs.size(); r++) {
        uint32_t per = runs[r].b;
        if (per <= kPointEvery)
            continue;
        uint64_t end = std::min<uint64_t>(r + 1 < runs.size() ? runs[r + 1].a : uint64_t(chunks_) + 1, uint64_t(chunks_) + 1);
        uint64_t first = run_first_[r];
        for (uint64_t c = runs[r].a - 1; c + 1 < end && first < count_; c++, first += per) {
            uint64_t off;
            if (!chunk_at(uint32_t(c), off))
                return;
            uint64_t last = std::min<uint64_t>(first + per, count_);
            for (uint64_t i = first; i < last; i++) {
                if (i > first && (i - first) % kPointEvery == 0) {
                    if (point_bytes() >= kPointBytes)
                        return;
                    keep_point(uint32_t(i), off);
                }
                uint32_t sz;
                if (!size_of(uint32_t(i), sz))
                    return;
                off += sz;
            }
        }
    }
}

bool Mp4Samples::stts_from(uint64_t t, bool by_time, uint32_t& j, uint32_t& s, uint64_t& tm)
{
    const Mp4Info& in = *info_;
    auto& pts = pts_->stts;
    auto it = by_time ? std::upper_bound(pts.begin(), pts.end(), t,
                                         [](uint64_t v, const std::pair<uint32_t, uint64_t>& p) { return v < p.second; })
                      : std::upper_bound(pts.begin(), pts.end(), t,
                                         [](uint64_t v, const std::pair<uint32_t, uint64_t>& p) { return v < p.first; });
    size_t k = size_t(it - pts.begin());
    k = k ? k - 1 : 0;
    j = uint32_t(k * kPointEvery);
    uint64_t ss = pts[k].first;
    tm = pts[k].second;
    for (; j < in.stts.count; j++) {
        Mp4Run r;
        if (!stts_entry(j, r))
            return false;
        uint64_t span = uint64_t(r.a) * r.b;
        if (by_time ? (r.b && t < sat_add(tm, span)) : t < ss + r.a)
            break;
        ss += r.a;
        tm = sat_add(tm, span);
        if ((j + 1) % kPointEvery == 0 && (j + 1) / kPointEvery == pts.size() && point_bytes() < kPointBytes)
            pts.push_back({uint32_t(std::min<uint64_t>(ss, UINT32_MAX)), tm});
    }
    s = uint32_t(std::min<uint64_t>(ss, UINT32_MAX));
    return true;
}

bool Mp4Samples::sample_at(uint64_t t, uint32_t& idx, uint64_t& start)
{
    uint32_t j, s;
    uint64_t tm;
    if (!stts_from(t, true, j, s, tm))
        return false;
    Mp4Run r;
    if (j < info_->stts.count && stts_entry(j, r) && r.b) {
        uint64_t k = (t - tm) / r.b;
        idx = uint32_t(std::min<uint64_t>(uint64_t(s) + k, UINT32_MAX));
        start = tm + k * r.b;
        return true;
    }
    idx = s;
    start = tm;
    return true;
}

uint32_t Mp4Samples::delta_of(uint32_t idx)
{
    uint32_t j, s;
    uint64_t tm;
    Mp4Run r;
    if (!stts_from(idx, false, j, s, tm) || j >= info_->stts.count || !stts_entry(j, r))
        return 0;
    return r.b;
}

bool Mp4Samples::run_of(uint32_t idx, uint32_t& j, uint32_t& first)
{
    if (!run_first_.empty()) {
        auto it = std::upper_bound(run_first_.begin(), run_first_.end(), idx);
        if (it == run_first_.begin() || it == run_first_.end())
            return false;
        j = uint32_t(it - run_first_.begin() - 1);
        first = run_first_[j];
        return j < info_->stsc_runs.size();
    }
    auto& pts = pts_->stsc;
    auto it = std::upper_bound(pts.begin(), pts.end(), idx);
    size_t k = it == pts.begin() ? 0 : size_t(it - pts.begin() - 1);
    j = uint32_t(k * kPointEvery);
    uint64_t s = pts[k];
    uint32_t n = info_->stsc.count;
    Mp4Run r, q;
    for (; j < n; j++) {
        if (!stsc_entry(j, r))
            return false;
        uint64_t b = uint64_t(chunks_) + 1;
        if (j + 1 < n) {
            if (!stsc_entry(j + 1, q))
                return false;
            b = q.a;
        }
        if (b < r.a)
            return false;
        b = std::min<uint64_t>(b, uint64_t(chunks_) + 1);
        uint64_t span = (b > r.a ? b - r.a : 0) * r.b;
        if (idx < s + span) {
            first = uint32_t(s);
            return true;
        }
        s = sat_add(s, span);
        if ((j + 1) % kPointEvery == 0 && (j + 1) / kPointEvery == pts.size() && point_bytes() < kPointBytes)
            pts.push_back(uint32_t(std::min<uint64_t>(s, UINT32_MAX)));
    }
    return false;
}

bool Mp4Samples::load_run(uint32_t j, uint32_t first)
{
    Mp4Run r, q;
    if (!stsc_entry(j, r))
        return false;
    uint64_t b = uint64_t(chunks_) + 1;
    if (j + 1 < info_->stsc.count) {
        if (!stsc_entry(j + 1, q))
            return false;
        b = q.a;
    }
    if (b < r.a)
        return false;
    run_ = j;
    run_c_ = r.a - 1;
    run_end_ = uint32_t(std::min<uint64_t>(b, uint64_t(chunks_) + 1) - 1);
    run_s_ = first;
    per_ = r.b;
    return true;
}

bool Mp4Samples::seek(uint32_t idx)
{
    if (idx >= count_)
        return false;
    uint32_t j, first;
    if (!run_of(idx, j, first) || !load_run(j, first) || !per_)
        return false;
    uint32_t k = (idx - first) / per_;
    uint64_t c = uint64_t(run_c_) + k;
    if (c >= run_end_ || c >= chunks_)
        return false;
    c_ = uint32_t(c);
    cs_ = first + k * per_;
    ce_ = uint32_t(std::min<uint64_t>(uint64_t(cs_) + per_, UINT32_MAX));
    if (!chunk_at(c_, off_))
        return false;
    uint32_t from = cs_;
    if (per_ > kPointEvery) {
        auto& big = pts_->big;
        auto it = std::upper_bound(big.begin(), big.end(), std::make_pair(idx, UINT64_MAX));
        if (it != big.begin() && std::prev(it)->first >= cs_) {
            from = std::prev(it)->first;
            off_ = std::prev(it)->second;
        }
    }
    for (uint32_t i = from; i < idx; i++) {
        uint32_t sz;
        if (!size_of(i, sz))
            return false;
        off_ += sz;
        if (per_ > kPointEvery && (i + 1 - cs_) % kPointEvery == 0)
            keep_point(i + 1, off_);
    }
    n_ = idx;
    return true;
}

bool Mp4Samples::next(uint64_t& off, uint32_t& size)
{
    if (n_ >= count_)
        return false;
    while (n_ >= ce_) {
        if (!per_ || c_ + 1 >= run_end_) {
            uint64_t s = uint64_t(run_s_) + uint64_t(run_end_ - run_c_) * per_;
            if (!load_run(run_ + 1, uint32_t(std::min<uint64_t>(s, UINT32_MAX))))
                return false;
            c_ = run_c_;
            cs_ = run_s_;
        } else {
            c_++;
            cs_ = ce_;
        }
        if (c_ >= chunks_ || c_ >= run_end_)
            continue;
        ce_ = uint32_t(std::min<uint64_t>(uint64_t(cs_) + per_, UINT32_MAX));
        if (per_ && !chunk_at(c_, off_))
            return false;
    }
    if (!size_of(n_, size))
        return false;
    off = off_;
    off_ += size;
    n_++;
    if (per_ > kPointEvery && (n_ - cs_) % kPointEvery == 0 && n_ < ce_)
        keep_point(n_, off_);
    return true;
}

void set_mp4_stream_kb(uint32_t kb)
{
    g_stream_kb.store(kb, std::memory_order_relaxed);
}

}
