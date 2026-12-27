#include "blob.h"

#include <cerrno>
#include <cstring>
#include <unistd.h>

#include "../lib/hidden.h"
#include "../lib/util.h"
#include "text.h"

namespace fd {

namespace {

bool table_of(ReadKind k, int t)
{
    if (k == ReadKind::Open)
        return t >= kBlobMeta && t <= kBlobToc;
    if (k == ReadKind::Item)
        return t >= kBlobStyle && t <= kBlobAnchor;
    return false;
}

uint32_t cut_point(const char* s, uint32_t n, uint32_t cap)
{
    if (n <= cap)
        return n;
    uint32_t k = cap;
    while (k > 0 && ((unsigned char)s[k] & 0xC0) == 0x80)
        k--;
    return k;
}

bool write_all(int fd, const void* p, size_t n, off_t at)
{
    const uint8_t* b = (const uint8_t*)p;
    size_t done = 0;
    while (done < n) {
        ssize_t w = pwrite_at(fd, b + done, n - done, at + (off_t)done);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return false;
        done += (size_t)w;
    }
    return true;
}

uint8_t* copy(int fd, uint32_t n, Arena& a)
{
    uint8_t* p = (uint8_t*)a.alloc(n);
    if (!p)
        return nullptr;
    size_t got = 0;
    while (got < n) {
        ssize_t r = pread(fd, p + got, n - got, (off_t)got);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return nullptr;
        got += (size_t)r;
    }
    return p;
}

struct Blob {
    const BlobHead* head = nullptr;
    uint8_t* row[kBlobTables] = {};
    const char* pool = nullptr;
};

const char* reply_ok(const ReadReply& r, ReadKind kind, uint32_t seq, uint32_t cap, size_t floor)
{
    if (r.kind != (uint16_t)kind || r.seq != seq)
        return "reply";
    if (r.status != (uint8_t)ReadStatus::Ok)
        return "status";
    if (r.length < floor || r.length > cap)
        return "length";
    return nullptr;
}

const char* blob_take(int fd, const ReadReply& r, ReadKind kind, uint32_t seq, uint32_t cap, Arena& a, Blob& b)
{
    if (const char* bad = reply_ok(r, kind, seq, cap, sizeof(BlobHead)))
        return bad;
    uint8_t* p = copy(fd, r.length, a);
    if (!p)
        return "copy";
    const BlobHead* h = (const BlobHead*)p;
    if (h->magic != kReadMagic || h->wire != kReadWire || h->kind != (uint16_t)kind || h->seq != seq ||
        h->length != r.length)
        return "head";
    uint64_t at = sizeof(BlobHead), off[kBlobTables];
    for (int t = 0; t < kBlobTables; t++) {
        if (h->count[t] && !table_of(kind, t))
            return "table";
        off[t] = at;
        at += (uint64_t)h->count[t] * kBlobRow[t];
    }
    if (at + h->pool != r.length || h->text > h->pool || (kind != ReadKind::Item && h->text))
        return "size";
    for (int t = 0; t < kBlobTables; t++)
        b.row[t] = p + (size_t)off[t];
    b.head = h;
    b.pool = (const char*)p + (size_t)at;
    return nullptr;
}

bool str_ok(const BlobStr& s, const char* pool, uint32_t pool_n, uint32_t lo, uint32_t max)
{
    return s.off <= pool_n && s.len <= pool_n - s.off && s.off >= lo && s.len <= max &&
           utf8_strict(pool + s.off, s.len);
}

bool shown_ok(const BlobStr& s, const char* pool, uint32_t pool_n, uint32_t max)
{
    if (!str_ok(s, pool, pool_n, 0, max))
        return false;
    const uint8_t* p = (const uint8_t*)pool + s.off;
    for (const uint8_t* e = p + s.len; p < e;) {
        uint32_t c = utf8_take(p, e);
        if (c == 0x1f3f4)
            p += text_flag_tags((const char*)p, (const char*)e);
        else if (text_mark(c))
            return false;
    }
    return true;
}

bool point(const char* text, uint32_t n, uint32_t at)
{
    return at <= n && (at == n || ((unsigned char)text[at] & 0xC0) != 0x80);
}

int16_t clamp16(int16_t v, int lo, int hi) { return (int16_t)(v < lo ? lo : v > hi ? hi : v); }

bool style_fix(BlobStyle& s)
{
    if (s.mode >= (uint8_t)ReadMode::Count || s.orient >= (uint8_t)ReadOrient::Count ||
        s.combine >= (uint8_t)ReadCombine::Count || s.emph >= (uint8_t)ReadEmph::Count ||
        s.family >= (uint8_t)ReadFamily::Count || s.weight >= (uint8_t)ReadWeight::Count ||
        s.align >= (uint8_t)ReadAlign::Count || s.display >= (uint8_t)ReadDisplay::Count ||
        s.before >= (uint8_t)ReadBreak::Count || s.after >= (uint8_t)ReadBreak::Count || s.pct >> kLenPct)
        return false;
    auto pct = [&](int i) { return (s.pct >> i & 1) != 0; };
    s.indent = pct(kLenIndent) ? clamp16(s.indent, kPctMin, kPctMax) : clamp16(s.indent, kIndentMin, kIndentMax);
    for (int i = 0; i < 4; i++) {
        s.margin[i] = pct(kLenMargin0 + i) ? clamp16(s.margin[i], kPctMin, kPctMax)
                                           : clamp16(s.margin[i], kMarginMin, kMarginMax);
        s.padding[i] = pct(kLenPadding0 + i) ? clamp16(s.padding[i], 0, kPctMax)
                                             : clamp16(s.padding[i], kPaddingMin, kPaddingMax);
        if (s.box[i])
            s.box[i] = pct(kLenBox0 + i) ? clamp16(s.box[i], kBoxPctMin, kPctMax) : clamp16(s.box[i], kBoxMin, kBoxMax);
    }
    if (s.line)
        s.line = clamp16(s.line, kLineMin, kLineMax);
    s.spacing = clamp16(s.spacing, kSpacingMin, kSpacingMax);
    s.size = clamp16(s.size, kFontMin, kFontMax);
    return true;
}

}

void BlobOut::begin(int fd, ReadKind kind, uint32_t seq, uint32_t cap)
{
    fd_ = fd;
    head_ = BlobHead{};
    head_.kind = (uint16_t)kind;
    head_.seq = seq;
    cap_ = cap;
    at_ = sizeof(BlobHead);
    next_ = 0;
    bad_ = cap < sizeof(BlobHead);
    pooled_ = false;
}

bool BlobOut::put(const void* p, size_t n)
{
    if (bad_ || n > cap_ - at_ || !write_all(fd_, p, n, (off_t)at_)) {
        bad_ = true;
        return false;
    }
    at_ += (uint32_t)n;
    return true;
}

bool BlobOut::rows(BlobTable t, const void* p, uint32_t n)
{
    if (bad_ || pooled_ || t < next_ || !table_of((ReadKind)head_.kind, t)) {
        bad_ = true;
        return false;
    }
    next_ = t + 1;
    if (!n)
        return true;
    uint64_t bytes = (uint64_t)n * kBlobRow[t];
    if (bytes > cap_ - at_ || !put(p, (size_t)bytes)) {
        bad_ = true;
        return false;
    }
    head_.count[t] = n;
    return true;
}

bool BlobOut::text(const char* p, uint32_t n)
{
    if (bad_ || pooled_ || head_.kind != (uint16_t)ReadKind::Item || !put(p, n)) {
        bad_ = true;
        return false;
    }
    pooled_ = true;
    next_ = kBlobTables;
    head_.text = n;
    head_.pool = n;
    return true;
}

bool BlobOut::pool(const char* p, uint32_t n)
{
    if (!put(p, n))
        return false;
    pooled_ = true;
    next_ = kBlobTables;
    head_.pool += n;
    return true;
}

uint32_t BlobOut::end()
{
    if (bad_)
        return 0;
    head_.length = at_;
    if (!write_all(fd_, &head_, sizeof head_, 0)) {
        bad_ = true;
        return 0;
    }
    return at_;
}

uint32_t shelf_write(int fd, uint32_t seq, uint32_t cap, const ReadMeta& m, ShelfCover cover, const uint32_t* pix)
{
    int px = cover == ShelfCover::Ok ? kThumbMax : 0;
    size_t pixels = (size_t)px * px * 4;
    if (sizeof(ShelfHead) + pixels > cap)
        return 0;
    ShelfHead h;
    h.seq = seq;
    h.mode = (uint8_t)m.mode;
    h.dir = (uint8_t)m.dir;
    h.cover = (uint8_t)cover;
    h.title_n = (uint16_t)cut_point(m.title, m.title_n, kTitleField);
    h.creator_n = (uint16_t)cut_point(m.creator, m.creator_n, kCreatorField);
    h.lang_n = (uint16_t)cut_point(m.lang, m.lang_n, kLangField);
    memcpy(h.title, m.title, h.title_n);
    memcpy(h.creator, m.creator, h.creator_n);
    memcpy(h.lang, m.lang, h.lang_n);
    h.w = h.h = (uint16_t)px;
    if (!write_all(fd, &h, sizeof h, 0) || (pixels && !write_all(fd, pix, pixels, (off_t)sizeof h)))
        return 0;
    return (uint32_t)(sizeof h + pixels);
}

const char* blob_open(int fd, const ReadReply& r, uint32_t seq, uint64_t book_size, Arena& a, BookModel& out)
{
    Blob b;
    if (const char* bad = blob_take(fd, r, ReadKind::Open, seq, kOpenBlobMax, a, b))
        return bad;
    const BlobHead& h = *b.head;
    const BlobMeta* meta = (const BlobMeta*)b.row[kBlobMeta];
    const BlobEntry* e = (const BlobEntry*)b.row[kBlobEntry];
    const BlobSpine* sp = (const BlobSpine*)b.row[kBlobSpine];
    const BlobToc* toc = (const BlobToc*)b.row[kBlobToc];
    uint32_t ne = h.count[kBlobEntry], ns = h.count[kBlobSpine], nt = h.count[kBlobToc], np = h.pool;
    if (h.count[kBlobMeta] != 1 || ne > kManifestMax || !ns || ns > kSpineMax || nt > kTocMax)
        return "count";
    if (!shown_ok(meta->title, b.pool, np, kShownMax) || !shown_ok(meta->creator, b.pool, np, kShownMax) ||
        !shown_ok(meta->language, b.pool, np, kLangField) || !shown_ok(meta->ident, b.pool, np, kShownMax))
        return "meta";
    if (meta->dir >= (uint8_t)ReadDir::Count || meta->layout >= (uint8_t)ReadLayout::Count ||
        meta->mode >= (uint8_t)ReadMode::Count || meta->nav >= (uint8_t)ReadNav::Count)
        return "meta enum";
    if (meta->cover != kBlobNone && (meta->cover >= ne || !image_media(e[meta->cover].media)))
        return "cover";
    for (uint32_t i = 0; i < ne; i++) {
        const BlobEntry& x = e[i];
        if ((x.method != 0 && x.method != 8) || (x.method == 0 && x.csize != x.usize) ||
            x.media >= (uint8_t)ReadMedia::Count || (x.props & ~(kEntryCover | kEntryNav)) ||
            (uint64_t)x.data + x.csize > book_size || (uint64_t)x.data + x.csize > kBookFileMax)
            return "entry";
    }
    for (uint32_t i = 0; i < ns; i++) {
        const BlobSpine& s = sp[i];
        uint8_t media = s.entry < ne ? e[s.entry].media : (uint8_t)ReadMedia::Count;
        if ((media != (uint8_t)ReadMedia::Xhtml && media != (uint8_t)ReadMedia::Svg) || s.linear > 1 || s.paged > 1)
            return "spine";
    }
    for (uint32_t i = 0; i < nt; i++) {
        const BlobToc& t = toc[i];
        if (!shown_ok(t.label, b.pool, np, kShownMax) || t.spine >= ns ||
            e[sp[t.spine].entry].media != (uint8_t)ReadMedia::Xhtml)
            return "toc";
        if (t.parent == kBlobNone ? t.depth != 0 : t.parent >= i || t.depth != toc[t.parent].depth + 1)
            return "toc parent";
        if (t.depth >= kTocDepth)
            return "toc depth";
    }
    out.meta = meta;
    out.entry = e;
    out.spine = sp;
    out.toc = toc;
    out.pool = b.pool;
    out.entries = ne;
    out.spines = ns;
    out.tocs = nt;
    out.pool_n = np;
    out.size = book_size;
    return nullptr;
}

const char* blob_item(int fd, const ReadReply& r, uint32_t seq, uint32_t cap, const BookModel& m, uint32_t spine,
                      Arena& a, ItemRuns& out)
{
    if (spine >= m.spines)
        return "spine";
    uint32_t usize = m.entry[m.spine[spine].entry].usize;
    Blob b;
    if (const char* bad = blob_take(fd, r, ReadKind::Item, seq, cap < kRunsMax ? cap : (uint32_t)kRunsMax, a, b))
        return bad;
    const BlobHead& h = *b.head;
    BlobStyle* st = (BlobStyle*)b.row[kBlobStyle];
    const BlobSpan* sn = (const BlobSpan*)b.row[kBlobSpan];
    const BlobBlock* bk = (const BlobBlock*)b.row[kBlobBlock];
    const BlobRuby* rb = (const BlobRuby*)b.row[kBlobRuby];
    const BlobPic* pc = (const BlobPic*)b.row[kBlobPic];
    const BlobAnchor* an = (const BlobAnchor*)b.row[kBlobAnchor];
    uint32_t nst = h.count[kBlobStyle], tn = h.text, pn = h.pool;
    const char* text = b.pool;
    if (h.count[kBlobPic] > kInlineImagesMax)
        return "count";
    if (!utf8_strict(text, tn))
        return "text";
    for (uint32_t i = 0; i < nst; i++)
        if (!style_fix(st[i]))
            return "style";
    uint32_t last = 0, src = 0;
    for (uint32_t i = 0; i < h.count[kBlobSpan]; i++) {
        const BlobSpan& s = sn[i];
        if (s.start >= s.end || s.start < last || !point(text, tn, s.start) || !point(text, tn, s.end) ||
            s.style >= nst || s.src < src || s.src > usize)
            return "span";
        last = s.end;
        src = s.src;
    }
    last = src = 0;
    for (uint32_t i = 0; i < h.count[kBlobBlock]; i++) {
        const BlobBlock& k = bk[i];
        bool head = k.kind == (uint8_t)ReadBlock::Head;
        if (k.text < last || !point(text, tn, k.text) || k.style >= nst || k.kind >= (uint8_t)ReadBlock::Count ||
            (head ? k.level < 1 || k.level > 6 : k.level != 0) || k.src < src || k.src > usize)
            return "block";
        last = k.text;
        src = k.src;
    }
    last = 0;
    for (uint32_t i = 0; i < h.count[kBlobRuby]; i++) {
        const BlobRuby& y = rb[i];
        BlobStr side{y.ruby, y.ruby_end - y.ruby};
        if (y.base >= y.base_end || y.base < last || !point(text, tn, y.base) || !point(text, tn, y.base_end) ||
            y.ruby >= y.ruby_end || !str_ok(side, b.pool, pn, tn, kShownMax))
            return "ruby";
        last = y.base_end;
    }
    last = src = 0;
    for (uint32_t i = 0; i < h.count[kBlobPic]; i++) {
        const BlobPic& p = pc[i];
        if (p.text < last || !point(text, tn, p.text) || p.entry >= m.entries ||
            (!image_media(m.entry[p.entry].media) && m.entry[p.entry].media != (uint8_t)ReadMedia::Svg) ||
            p.style >= nst || p.src < src || p.src > usize)
            return "pic";
        last = p.text;
        src = p.src;
    }
    last = src = 0;
    for (uint32_t i = 0; i < h.count[kBlobAnchor]; i++) {
        const BlobAnchor& x = an[i];
        if (x.text < last || !point(text, tn, x.text) || x.src < src || x.src > usize)
            return "anchor";
        last = x.text;
        src = x.src;
    }
    out.text = text;
    out.pool = b.pool;
    out.style = st;
    out.span = sn;
    out.block = bk;
    out.ruby = rb;
    out.pic = pc;
    out.anchor = an;
    out.text_n = tn;
    out.pool_n = pn;
    out.styles = nst;
    out.spans = h.count[kBlobSpan];
    out.blocks = h.count[kBlobBlock];
    out.rubies = h.count[kBlobRuby];
    out.pics = h.count[kBlobPic];
    out.anchors = h.count[kBlobAnchor];
    return nullptr;
}

bool image_media(uint8_t m) { return m == (uint8_t)ReadMedia::Jpeg || m == (uint8_t)ReadMedia::Png; }

const char* blob_image(int fd, const ReadReply& r, uint32_t seq, uint32_t cap, const BlobEntry& e,
                       uint32_t part, std::vector<uint8_t>& out)
{
    BlobHead h;
    if (!image_media(e.media) || e.method != 8)
        return "entry";
    if (const char* bad = reply_ok(r, ReadKind::Image, seq, cap, sizeof h))
        return bad;
    if (pread(fd, &h, sizeof h, 0) != (ssize_t)sizeof h)
        return "copy";
    if (h.magic != kReadMagic || h.wire != kReadWire || h.kind != (uint16_t)ReadKind::Image || h.seq != seq ||
        h.length != r.length || h.text)
        return "head";
    for (uint32_t n : h.count)
        if (n)
            return "table";
    size_t from = (size_t)part * kImagePart;
    if (e.usize > kImageBytesMax || from != out.size() || from > e.usize ||
        h.pool != std::min(kImagePart, (size_t)e.usize - from) || (uint64_t)h.pool + sizeof h != r.length)
        return "size";
    out.reserve(e.usize);
    out.resize(from + h.pool);
    for (size_t got = from; got < out.size();) {
        ssize_t n = pread(fd, out.data() + got, out.size() - got, (off_t)(sizeof h + got - from));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return "copy";
        got += (size_t)n;
    }
    return nullptr;
}

const char* blob_shelf(int fd, const ReadReply& r, uint32_t seq, uint32_t cap, Arena& a, ShelfRec& out)
{
    if (const char* bad = reply_ok(r, ReadKind::Shelf, seq, cap, sizeof(ShelfHead)))
        return bad;
    uint8_t* p = copy(fd, r.length, a);
    if (!p)
        return "copy";
    const ShelfHead& h = *(const ShelfHead*)p;
    if (h.magic != kReadMagic || h.wire != kReadWire || h.kind != (uint16_t)ReadKind::Shelf || h.seq != seq)
        return "head";
    if (h.mode >= (uint8_t)ReadMode::Count || h.dir >= (uint8_t)ReadDir::Count ||
        h.cover >= (uint8_t)ShelfCover::Count)
        return "enum";
    if (h.title_n > kTitleField || h.creator_n > kCreatorField || h.lang_n > kLangField)
        return "field";
    bool none = h.w == 0 && h.h == 0;
    if (none != (h.cover != (uint8_t)ShelfCover::Ok) ||
        (!none && (h.w < 1 || h.w > kThumbMax || h.h < 1 || h.h > kThumbMax)))
        return "dims";
    size_t pixels = (size_t)h.w * h.h;
    if (r.length != sizeof(ShelfHead) + pixels * 4)
        return "length";
    if (!utf8_strict(h.title, h.title_n) || !utf8_strict(h.creator, h.creator_n) || !utf8_strict(h.lang, h.lang_n))
        return "utf8";
    out.title_n = (uint32_t)shown_cut(h.title, h.title_n, out.title, sizeof out.title);
    out.creator_n = (uint32_t)shown_cut(h.creator, h.creator_n, out.creator, sizeof out.creator);
    out.lang_n = (uint32_t)shown_cut(h.lang, h.lang_n, out.lang, sizeof out.lang);
    out.mode = (ReadMode)h.mode;
    out.dir = (ReadDir)h.dir;
    out.cover = (ShelfCover)h.cover;
    out.w = h.w;
    out.h = h.h;
    uint32_t* px = (uint32_t*)(p + sizeof(ShelfHead));
    for (size_t i = 0; i < pixels; i++)
        px[i] &= 0x00FFFFFFu;
    out.px = pixels ? px : nullptr;
    return nullptr;
}

}
