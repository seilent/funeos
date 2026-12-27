#include <cstring>

#include "helper.h"
#include "opf.h"

namespace fd {

namespace {

constexpr size_t kShelfKeep = Arena::taken((size_t)kZipEntriesMax * sizeof(ZipEntry)) +
                              ReadVec<EpubItem>::grown(kManifestMax) + ReadVec<int32_t>::grown(kManifestMax) +
                              ReadVec<char>::grown(kShownMax + kShownMax + kLangField + kShownMax) +
                              Arena::taken(kReadChunk) + Arena::taken(kOutChunk) + kInflateState +
                              Arena::taken(kInflateWindow);
static_assert((kReadShelfBookKb << 10) >= kShelfKeep,
              "the shelf book arena holds a book at its shelf caps and the cover inflate");

bool cover_media(Media m) { return m == Media::Jpeg || m == Media::Png; }

uint32_t field(const EpubBook& b, const EpubText& t, char* out, uint32_t cap)
{
    uint32_t n = t.len < cap ? t.len : cap;
    if (n)
        memcpy(out, b.pool.p + t.at, n);
    return n;
}

}

ReadStatus read_meta(ReadJob& j, ReadMeta& m)
{
    EpubBook& b = epub_book();
    b.ready = false;
    j.book->reset();
    ReadStatus st = epub_shelf(j, b);
    if (st != ReadStatus::Ok)
        return st;
    m.title_n = field(b, b.meta.title, m.title, kTitleField);
    m.creator_n = field(b, b.meta.creator, m.creator, kCreatorField);
    m.lang_n = field(b, b.meta.lang, m.lang, kLangField);
    m.mode = b.meta.mode;
    m.dir = b.meta.pdir;
    int32_t c = b.meta.cover;
    m.cover = c >= 0 && b.items[(uint32_t)c].entry >= 0 && cover_media(b.items[(uint32_t)c].media);
    j.work->reset();
    b.ready = true;
    return ReadStatus::Ok;
}

ReadStatus read_cover(ReadJob& j, ReadCover& c)
{
    EpubBook& b = epub_book();
    c = ReadCover{};
    int32_t ci = b.meta.cover;
    if (!b.ready || ci < 0 || b.items[(uint32_t)ci].entry < 0 || !cover_media(b.items[(uint32_t)ci].media))
        return j.refuse(ReadPart::Size, ReadWhy::Entry);
    uint32_t e = (uint32_t)b.items[(uint32_t)ci].entry;
    const ZipEntry& z = b.zip.at(e);
    if (z.usize > board::kMem.art_source)
        return j.refuse(ReadPart::Size, ReadWhy::Entry);
    uint8_t* buf = (uint8_t*)j.work->alloc(z.usize ? z.usize : 1);
    if (!buf)
        return j.no_room();
    ZipRead zr;
    zr.scratch(*j.book);
    uint32_t n = 0;
    ReadStatus st = zr.open(j, b.zip, e, z.usize, ReadPart::Size);
    if (st == ReadStatus::Ok)
        st = read_entry(j, zr, buf, z.usize, n);
    if (st != ReadStatus::Ok)
        return st;
    c.mem = buf;
    c.n = n;
    return ReadStatus::Ok;
}

}
