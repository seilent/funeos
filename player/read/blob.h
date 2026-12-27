#pragma once
#include <cstddef>
#include <cstdint>

#include "../lib/arena.h"
#include "../lib/art.h"
#include "caps.h"
#include "read.h"

namespace fd {

constexpr uint32_t kReadMagic = 0x64616572u;
constexpr uint16_t kReadWire = 1;
constexpr uint32_t kBlobNone = 0xFFFFFFFFu;

enum class ReadKind : uint16_t { Ready, Open, Item, Image, Shelf, Count };
enum class ReadRole : uint8_t { Open, Shelf, Count };

constexpr bool read_serves(ReadRole r, ReadKind k)
{
    return r == ReadRole::Shelf ? k == ReadKind::Shelf
                                : k == ReadKind::Open || k == ReadKind::Item || k == ReadKind::Image;
}

struct ReadAsk {
    uint32_t magic = kReadMagic;
    uint16_t wire = kReadWire;
    uint16_t kind = 0;
    uint32_t seq = 0;
    uint32_t index = 0;
    uint64_t size = 0;
    uint32_t cap = 0;
    uint32_t budget_ms = 0;
};
static_assert(sizeof(ReadAsk) == 32, "the request record");

struct ReadReply {
    uint32_t magic = kReadMagic;
    uint16_t wire = kReadWire;
    uint16_t kind = 0;
    uint32_t seq = 0;
    uint8_t status = 0, part = 0, why = 0, role = 0;
    uint32_t length = 0;
};
static_assert(sizeof(ReadReply) == 20, "the reply record");

enum class ReadMedia : uint8_t { Other, Xhtml, Svg, Jpeg, Png, Count };
enum class ReadDir : uint8_t { Default, Ltr, Rtl, Count };
enum class ReadMode : uint8_t { Unset, Horizontal, Vertical, Count };
enum class ReadLayout : uint8_t { Reflow, Paged, Count };
enum class ReadNav : uint8_t { None, Nav, Ncx, Count };
enum class ReadOrient : uint8_t { Mixed, Upright, Sideways, Count };
enum class ReadCombine : uint8_t { None, All, Count };
enum class ReadEmph : uint8_t { None, FilledSesame, OpenSesame, FilledDot, OpenDot, Count };
enum class ReadFamily : uint8_t { Serif, Sans, Count };
enum class ReadWeight : uint8_t { Normal, Bold, Count };
enum class ReadAlign : uint8_t { Start, End, Left, Right, Center, Count };
enum class ReadDisplay : uint8_t { Inline, Block, ListItem, Count };
enum class ReadBreak : uint8_t { None, Page, Count };
enum class ReadBlock : uint8_t { Para, Head, Item, Rule, Count };

constexpr uint8_t kEntryCover = 1, kEntryNav = 2;

enum BlobTable : uint8_t {
    kBlobMeta,
    kBlobEntry,
    kBlobSpine,
    kBlobToc,
    kBlobStyle,
    kBlobSpan,
    kBlobBlock,
    kBlobRuby,
    kBlobPic,
    kBlobAnchor,
    kBlobTables
};

struct BlobHead {
    uint32_t magic = kReadMagic;
    uint16_t wire = kReadWire;
    uint16_t kind = 0;
    uint32_t seq = 0;
    uint32_t length = 0;
    uint32_t text = 0;
    uint32_t pool = 0;
    uint32_t count[kBlobTables] = {};
};
static_assert(sizeof(BlobHead) == 64, "the blob header");
constexpr size_t kImagePart = board::kReader ? kRunsMax - sizeof(BlobHead) : 0;
static_assert(kManifestMax <= 1u << 16, "an image request holds its entry and its part");

struct BlobStr {
    uint32_t off = 0, len = 0;
};

struct BlobMeta {
    BlobStr title, creator, language, ident;
    uint32_t cover = kBlobNone;
    uint8_t dir = 0, layout = 0, mode = 0, nav = 0;
};
static_assert(sizeof(BlobMeta) == 40, "the book meta row");

struct BlobEntry {
    uint32_t data = 0, csize = 0, usize = 0;
    uint8_t method = 0, media = 0, props = 0, pad = 0;
};
static_assert(sizeof(BlobEntry) == 16, "the entry row");

struct BlobSpine {
    uint32_t entry = 0;
    uint8_t linear = 1, paged = 0, pad[2] = {};
};
static_assert(sizeof(BlobSpine) == 8, "the spine row");

struct BlobToc {
    BlobStr label;
    uint64_t frag = 0;
    uint32_t spine = 0, parent = kBlobNone, depth = 0, pad = 0;
};
static_assert(sizeof(BlobToc) == 32, "the toc row");

enum StyleLen : uint8_t {
    kLenIndent,
    kLenMargin0,
    kLenPadding0 = kLenMargin0 + 4,
    kLenBox0 = kLenPadding0 + 4,
    kLenPct = kLenBox0 + 4
};

struct BlobStyle {
    int16_t indent = 0, line = 0, spacing = 0, size = kEmQ;
    int16_t margin[4] = {}, padding[4] = {}, box[4] = {};
    uint16_t pct = 0;
    uint8_t mode = 0, orient = 0, combine = 0, emph = 0, family = 0, weight = 0, align = 0, display = 0, before = 0,
            after = 0;
    uint8_t pad[4] = {};
};
static_assert(sizeof(BlobStyle) == 48, "the style row");

struct BlobSpan {
    uint32_t start = 0, end = 0, style = 0, src = 0;
};

struct BlobBlock {
    uint32_t text = 0, src = 0, style = 0;
    uint8_t kind = 0, level = 0, pad[2] = {};
};

struct BlobRuby {
    uint32_t base = 0, base_end = 0, ruby = 0, ruby_end = 0;
};

struct BlobPic {
    uint32_t text = 0, entry = 0, style = 0, src = 0;
    uint16_t w = 0, h = 0;
    uint32_t pad = 0;
};

struct BlobAnchor {
    uint64_t id = 0;
    uint32_t text = 0, src = 0;
};

static_assert(sizeof(BlobSpan) == 16 && sizeof(BlobBlock) == 16 && sizeof(BlobRuby) == 16 &&
                  sizeof(BlobPic) == 24 && sizeof(BlobAnchor) == 16,
              "the item rows");

constexpr uint32_t kBlobRow[kBlobTables] = {sizeof(BlobMeta),  sizeof(BlobEntry), sizeof(BlobSpine), sizeof(BlobToc),
                                            sizeof(BlobStyle), sizeof(BlobSpan),  sizeof(BlobBlock), sizeof(BlobRuby),
                                            sizeof(BlobPic),   sizeof(BlobAnchor)};

constexpr uint32_t kShelfNoCover = 1;

enum class ShelfCover : uint8_t { None, Ok, Slow, Large, Broken, Count };

struct ShelfHead {
    uint32_t magic = kReadMagic;
    uint16_t wire = kReadWire;
    uint16_t kind = (uint16_t)ReadKind::Shelf;
    uint32_t seq = 0;
    uint8_t mode = 0, dir = 0, cover = 0, pad = 0;
    uint16_t title_n = 0, creator_n = 0, lang_n = 0, pad2 = 0;
    uint16_t w = 0, h = 0;
    char title[kTitleField] = {}, creator[kCreatorField] = {}, lang[kLangField] = {};
};
static_assert(sizeof(ShelfHead) == 28 + kTitleField + kCreatorField + kLangField, "the shelf record header");

constexpr size_t kShelfRecordMax = sizeof(ShelfHead) + (size_t)kThumbMax * kThumbMax * 4;

struct ReadMeta {
    char title[kTitleField], creator[kCreatorField], lang[kLangField];
    uint32_t title_n = 0, creator_n = 0, lang_n = 0;
    ReadMode mode = ReadMode::Unset;
    ReadDir dir = ReadDir::Default;
    bool cover = false;
};

struct ReadCover {
    const uint8_t* mem = nullptr;
    size_t n = 0;
};

class BlobOut {
public:
    void begin(int fd, ReadKind kind, uint32_t seq, uint32_t cap);
    bool rows(BlobTable t, const void* p, uint32_t n);
    bool text(const char* p, uint32_t n);
    bool pool(const char* p, uint32_t n);
    uint32_t end();

private:
    bool put(const void* p, size_t n);

    int fd_ = -1;
    BlobHead head_{};
    uint32_t cap_ = 0, at_ = 0;
    int next_ = 0;
    bool bad_ = false, pooled_ = false;
};

uint32_t shelf_write(int fd, uint32_t seq, uint32_t cap, const ReadMeta& m, ShelfCover cover, const uint32_t* pix);

struct BookModel {
    const BlobMeta* meta = nullptr;
    const BlobEntry* entry = nullptr;
    const BlobSpine* spine = nullptr;
    const BlobToc* toc = nullptr;
    const char* pool = nullptr;
    uint32_t entries = 0, spines = 0, tocs = 0, pool_n = 0;
    uint64_t size = 0;
};

struct ItemRuns {
    const char* text = nullptr;
    const char* pool = nullptr;
    BlobStyle* style = nullptr;
    const BlobSpan* span = nullptr;
    const BlobBlock* block = nullptr;
    const BlobRuby* ruby = nullptr;
    const BlobPic* pic = nullptr;
    const BlobAnchor* anchor = nullptr;
    uint32_t text_n = 0, pool_n = 0, styles = 0, spans = 0, blocks = 0, rubies = 0, pics = 0, anchors = 0;
};

struct ShelfRec {
    char title[kTitleField], creator[kCreatorField], lang[kLangField];
    uint32_t title_n = 0, creator_n = 0, lang_n = 0;
    ReadMode mode = ReadMode::Unset;
    ReadDir dir = ReadDir::Default;
    ShelfCover cover = ShelfCover::None;
    int w = 0, h = 0;
    const uint32_t* px = nullptr;
};

const char* blob_open(int fd, const ReadReply& r, uint32_t seq, uint64_t book_size, Arena& a, BookModel& out);
const char* blob_item(int fd, const ReadReply& r, uint32_t seq, uint32_t cap, const BookModel& m, uint32_t spine,
                      Arena& a, ItemRuns& out);
const char* blob_image(int fd, const ReadReply& r, uint32_t seq, uint32_t cap, const BlobEntry& e,
                       uint32_t part, std::vector<uint8_t>& out);
bool image_media(uint8_t m);
const char* blob_shelf(int fd, const ReadReply& r, uint32_t seq, uint32_t cap, Arena& a, ShelfRec& out);

}
