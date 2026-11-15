#include "mp4.h"
#include <cstdlib>
#include <cstring>

namespace fa {

namespace {

constexpr uint64_t kMaxMoov = 16u << 20;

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

struct Parser {
    Mp4Info& info;
    bool in_sound = false;
    bool done_track = false;
    std::vector<std::pair<uint32_t, uint32_t>> stsc;
    std::vector<uint64_t> chunks;
    uint32_t fixed_size = 0;
    int64_t elst_media_time = -1;
    uint64_t elst_dur = 0;
    bool elst = false;

    explicit Parser(Mp4Info& i) : info(i) {}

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

    void meta(const Box& b)
    {
        const uint8_t* p = b.body;
        const uint8_t* end = b.body + b.size;
        if (b.size >= 12 && be32(p + 4) != fourcc("hdlr"))
            p += 4;
        children(p, end);
    }

    void freeform(const Box& b)
    {
        const uint8_t* p = b.body;
        const uint8_t* end = b.body + b.size;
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

    void box(const Box& b, bool entry_children)
    {
        const uint8_t* p = b.body;
        uint64_t n = b.size;
        switch (b.type) {
        case fourcc("moov"):
        case fourcc("mdia"):
        case fourcc("minf"):
        case fourcc("stbl"):
        case fourcc("edts"):
        case fourcc("udta"):
        case fourcc("ilst"):
            children(p, p + n);
            return;
        case fourcc("wave"):
            children(p, p + n, entry_children);
            return;
        case fourcc("trak"): {
            if (done_track)
                return;
            in_sound = false;
            elst = false;
            elst_media_time = -1;
            elst_dur = 0;
            children(p, p + n);
            if (in_sound) {
                done_track = true;
                info.has_elst = elst;
                info.elst_media_time = elst_media_time;
                info.elst_duration = elst_dur;
            }
            return;
        }
        case fourcc("meta"):
            meta(b);
            return;
        case fourcc("----"):
            freeform(b);
            return;
        case fourcc("mvhd"):
            if (n >= 20)
                info.movie_timescale = p[0] == 1 ? (n >= 24 ? be32(p + 20) : 0) : be32(p + 12);
            return;
        case fourcc("mdhd"):
            if (!done_track && n >= 20)
                info.timescale = p[0] == 1 ? (n >= 24 ? be32(p + 20) : 0) : be32(p + 12);
            return;
        case fourcc("hdlr"):
            if (!done_track && n >= 12 && be32(p + 8) == fourcc("soun"))
                in_sound = true;
            return;
        case fourcc("elst"): {
            if (done_track || n < 8)
                return;
            uint32_t count = be32(p + 4);
            bool v1 = p[0] == 1;
            const uint8_t* q = p + 8;
            uint32_t esz = v1 ? 20 : 12;
            for (uint32_t i = 0; i < count && q + esz <= p + n; i++, q += esz) {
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
        switch (b.type) {
        case fourcc("stsd"):
            if (n >= 8)
                children(p + 8, p + n);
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
        case fourcc("stts"): {
            if (n < 8)
                return;
            uint32_t count = be32(p + 4);
            info.stts.clear();
            info.total = 0;
            for (uint32_t i = 0; i < count && 8 + uint64_t(i) * 8 + 8 <= n; i++) {
                uint32_t c = be32(p + 8 + i * 8), d = be32(p + 12 + i * 8);
                info.stts.push_back({c, d});
                info.total += uint64_t(c) * d;
            }
            return;
        }
        case fourcc("stsz"): {
            if (n < 12)
                return;
            fixed_size = be32(p + 4);
            uint32_t count = be32(p + 8);
            info.sizes.clear();
            if (fixed_size) {
                info.sizes.assign(count, fixed_size);
                return;
            }
            for (uint32_t i = 0; i < count && 12 + uint64_t(i) * 4 + 4 <= n; i++)
                info.sizes.push_back(be32(p + 12 + i * 4));
            return;
        }
        case fourcc("stsc"): {
            if (n < 8)
                return;
            uint32_t count = be32(p + 4);
            stsc.clear();
            for (uint32_t i = 0; i < count && 8 + uint64_t(i) * 12 + 12 <= n; i++)
                stsc.push_back({be32(p + 8 + i * 12), be32(p + 12 + i * 12)});
            return;
        }
        case fourcc("stco"):
        case fourcc("co64"): {
            if (n < 8)
                return;
            uint32_t count = be32(p + 4);
            bool w = b.type == fourcc("co64");
            chunks.clear();
            for (uint32_t i = 0; i < count && 8 + uint64_t(i + 1) * (w ? 8 : 4) <= n; i++)
                chunks.push_back(w ? be64(p + 8 + i * 8) : be32(p + 8 + i * 4));
            return;
        }
        default:
            return;
        }
    }

    bool build_offsets()
    {
        info.offsets.clear();
        info.offsets.reserve(info.sizes.size());
        size_t s = 0;
        for (size_t c = 0; c < chunks.size() && s < info.sizes.size(); c++) {
            uint32_t per = 0;
            for (const auto& e : stsc)
                if (e.first <= c + 1)
                    per = e.second;
            uint64_t off = chunks[c];
            for (uint32_t i = 0; i < per && s < info.sizes.size(); i++, s++) {
                info.offsets.push_back(off);
                off += info.sizes[s];
            }
        }
        return info.offsets.size() == info.sizes.size();
    }
};

}

bool mp4_parse(Source* src, Mp4Info& info, std::string& err)
{
    info = Mp4Info{};
    int64_t pos = 0;
    int64_t fsize = src->size();
    std::vector<uint8_t> moov;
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
            if (size > kMaxMoov) {
                err = "moov too large";
                return false;
            }
            moov.resize(size_t(size));
            if (src->pread(moov.data(), int64_t(size), pos) != int64_t(size)) {
                err = "short moov";
                return false;
            }
            break;
        }
        pos += int64_t(size);
    }
    if (moov.empty()) {
        err = "no moov";
        return false;
    }
    Parser p(info);
    const uint8_t* q = moov.data();
    Box b;
    if (!next_box(q, moov.data() + moov.size(), b)) {
        err = "bad moov";
        return false;
    }
    p.box(b, false);
    if (!p.done_track || !info.codec) {
        err = "no audio track";
        return false;
    }
    if (!p.build_offsets()) {
        err = "bad sample table";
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

}
