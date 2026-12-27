#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "css.h"
#include "read.h"
#include "xml.h"
#include "zip.h"

namespace fd {

enum class Media : uint8_t { Other, Xhtml, Css, Jpeg, Png, Gif, Svg, Ncx, Font, Count };

enum : uint8_t { kItemNav = 1, kItemCover = 2 };
enum : uint8_t { kSpineLinear = 1, kSpineFixed = 2 };

struct EpubItem {
    uint64_t id = 0;
    int32_t entry = -1;
    Media media = Media::Other;
    uint8_t props = 0;
    uint16_t pad = 0;
};

struct EpubSpine {
    uint16_t item = 0;
    uint8_t flags = 0;
    uint8_t pad = 0;
};

struct EpubToc {
    uint32_t label = 0, len = 0;
    uint64_t frag = 0;
    uint16_t spine = 0;
    int16_t parent = -1;
    uint32_t depth = 0;
};

struct EpubText {
    uint32_t at = 0, len = 0;
};

struct EpubMeta {
    EpubText title, creator, lang, ident;
    int32_t cover = -1;
    int32_t toc_item = -1;
    int32_t ncx_item = -1;
    ReadMode mode = ReadMode::Unset;
    ReadDir pdir = ReadDir::Default;
    uint8_t fixed = 0;
    ReadNav toc = ReadNav::None;
};

struct EpubBook {
    Zip zip;
    int32_t opf = -1;
    char opf_name[kZipNameMax] = {};
    uint32_t opf_len = 0;
    bool ready = false;
    EpubMeta meta;
    ReadVec<EpubItem> items;
    ReadVec<EpubSpine> spine;
    ReadVec<EpubToc> toc;
    ReadVec<char> pool;
    ReadVec<uint16_t> item_of;
    ReadVec<uint16_t> rows;
    ReadVec<uint16_t> row_of;
    ReadVec<uint16_t> sheets;
    ReadVec<int32_t> sealed;
    CssSet css;
    CssCount count;
    uint32_t css_bytes = 0;
};

ReadStatus read_pull(ReadJob& j, ZipRead& zr, Xml& x, XmlTok& t);
ReadStatus read_entry(ReadJob& j, ZipRead& zr, uint8_t* out, uint32_t cap, uint32_t& n);
Media media_of(std::string_view type);

ReadStatus epub_open(ReadJob& j, EpubBook& b);
ReadStatus epub_shelf(ReadJob& j, EpubBook& b);
size_t epub_blob_bytes(const EpubBook& b);
void image_size(ReadJob& j, ZipRead& zr, const Zip& z, uint32_t entry, bool png, uint16_t& w, uint16_t& h);
EpubBook& epub_book();

}
