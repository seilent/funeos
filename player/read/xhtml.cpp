#include <cstring>
#include <new>

#include "../lib/util.h"
#include "helper.h"
#include "opf.h"
#include "text.h"

namespace fd {

namespace {

static_assert(kStyleAttrMax >= kXmlValue, "a style attribute value fits the style buffers");

enum : uint16_t {
    kElBlock = 1u << 0,
    kElDrop = 1u << 1,
    kElItem = 1u << 2,
    kElHeading = 1u << 3,
    kElBr = 1u << 4,
    kElHr = 1u << 5,
    kElImg = 1u << 6,
    kElSvg = 1u << 7,
    kElRuby = 1u << 8,
    kElRb = 1u << 9,
    kElRt = 1u << 10,
    kElBold = 1u << 11,
    kElSmall = 1u << 12,
    kElBody = 1u << 13,
    kElHtml = 1u << 14
};

struct HtmlKind {
    const char* n;
    uint16_t f;
    uint8_t level;
};

const HtmlKind kElems[] = {{"html", kElBlock | kElHtml, 0},
                           {"body", kElBlock | kElBody, 0},
                           {"div", kElBlock, 0},
                           {"p", kElBlock, 0},
                           {"h1", kElBlock | kElHeading, 1},
                           {"h2", kElBlock | kElHeading, 2},
                           {"h3", kElBlock | kElHeading, 3},
                           {"h4", kElBlock | kElHeading, 4},
                           {"h5", kElBlock | kElHeading, 5},
                           {"h6", kElBlock | kElHeading, 6},
                           {"ol", kElBlock, 0},
                           {"ul", kElBlock, 0},
                           {"li", kElBlock | kElItem, 0},
                           {"blockquote", kElBlock, 0},
                           {"section", kElBlock, 0},
                           {"article", kElBlock, 0},
                           {"aside", kElBlock, 0},
                           {"header", kElBlock, 0},
                           {"footer", kElBlock, 0},
                           {"nav", kElBlock, 0},
                           {"figure", kElBlock, 0},
                           {"figcaption", kElBlock, 0},
                           {"hr", kElHr, 0},
                           {"br", kElBr, 0},
                           {"img", kElImg, 0},
                           {"svg", kElSvg, 0},
                           {"ruby", kElRuby, 0},
                           {"rb", kElRb, 0},
                           {"rt", kElRt, 0},
                           {"rp", kElDrop, 0},
                           {"strong", kElBold, 0},
                           {"b", kElBold, 0},
                           {"small", kElSmall, 0},
                           {"sup", kElSmall, 0},
                           {"sub", kElSmall, 0},
                           {"head", kElDrop, 0},
                           {"title", kElDrop, 0},
                           {"style", kElDrop, 0},
                           {"script", kElDrop, 0},
                           {"noscript", kElDrop, 0},
                           {"iframe", kElDrop, 0},
                           {"object", kElDrop, 0},
                           {"embed", kElDrop, 0},
                           {"video", kElDrop, 0},
                           {"audio", kElDrop, 0},
                           {"math", kElDrop, 0},
                           {"form", kElDrop, 0},
                           {"input", kElDrop, 0},
                           {"button", kElDrop, 0},
                           {"select", kElDrop, 0},
                           {"textarea", kElDrop, 0},
                           {"canvas", kElDrop, 0}};

const HtmlKind* kind_of(std::string_view name)
{
    for (const HtmlKind& k : kElems)
        if (ascii_ieq(name, k.n))
            return &k;
    return nullptr;
}

uint32_t ua_for(const HtmlKind* k, CssDecl* ua)
{
    static const int16_t kHead[7] = {64, 128, 96, 75, 64, 53, 43};
    uint32_t n = 0;
    if (!k)
        return 0;
    if (k->f & kElItem)
        ua[n++] = CssDecl{CssProp::Display, kUnitKey, (int16_t)ReadDisplay::ListItem};
    else if (k->f & kElBlock)
        ua[n++] = CssDecl{CssProp::Display, kUnitKey, (int16_t)ReadDisplay::Block};
    if (k->f & (kElBold | kElHeading))
        ua[n++] = CssDecl{CssProp::FontWeight, kUnitKey, (int16_t)ReadWeight::Bold};
    if (k->f & kElHeading)
        ua[n++] = CssDecl{CssProp::FontSize, kUnitRel, kHead[k->level]};
    if (k->f & kElSmall)
        ua[n++] = CssDecl{CssProp::FontSize, kUnitRel, 53};
    return n;
}

bool wide(uint32_t c)
{
    return (c >= 0x1100 && c <= 0x11FF) || (c >= 0x2E80 && c <= 0xA4CF) || (c >= 0xAC00 && c <= 0xD7A3) ||
           (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE4F) || (c >= 0xFF00 && c <= 0xFF60) ||
           (c >= 0xFFE0 && c <= 0xFFE6) || c >= 0x20000;
}

bool space_cp(uint32_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

bool hidden_cp(uint32_t c) { return c < 0x20 || (c >= 0x7f && c < 0xa0); }

struct HtmlFrame {
    uint32_t row = 0;
    uint16_t flags = 0;
    uint8_t block = 0;
    uint8_t pad = 0;
};

struct HtmlSpace {
    bool pend = false, nl = false, start = true;
    uint32_t prev = 0;
};

enum class HtmlPhase : uint8_t { Pre, Head, Body, Post };

struct HtmlBuild {
    ReadJob* j = nullptr;
    EpubBook* b = nullptr;
    Arena* a = nullptr;
    std::string_view base;
    Xml x;
    ZipRead zr;

    CssSet doc;
    CssCount count;
    Cascade cas;
    int16_t* book_pos = nullptr;
    ReadVec<int16_t> doc_pos;
    int16_t next_pos = 0;
    uint32_t links = 0, css_bytes = 0;

    HtmlFrame* fr = nullptr;
    CssElem* el = nullptr;
    BlobStyle* st = nullptr;
    uint32_t d = 0;
    BlobStyle root;

    HtmlPhase phase = HtmlPhase::Pre;
    bool has_html = false, in_style = false, style_ok = false;
    CssElem html_el;
    char* html_style = nullptr;
    uint32_t html_style_n = 0;
    char* sheet = nullptr;
    uint32_t sheet_n = 0;
    char* inl_buf = nullptr;
    CssDecl* inl = nullptr;

    uint32_t drop = 0, svg = 0, svg_n = 0, svg_row = 0;
    int32_t svg_item = -1;
    uint64_t svg_src = 0;
    bool svg_bad = false;

    int32_t ruby_frame = -1, rt_frame = -1;
    uint32_t base_at = 0, rt_base = 0, rt_base_end = 0, ruby_at = 0;
    bool in_rt = false;
    HtmlSpace ws, rws;
    bool cont = true;

    ReadVec<BlobStyle> styles;
    ReadVec<uint32_t> slots;
    ReadVec<BlobSpan> spans;
    ReadVec<BlobBlock> blocks;
    ReadVec<BlobRuby> rubies;
    ReadVec<BlobPic> pics;
    ReadVec<BlobAnchor> anchors;
    ReadVec<char> text, rpool;

    size_t bytes() const
    {
        return sizeof(BlobHead) + styles.bytes() + spans.bytes() + blocks.bytes() + rubies.bytes() + pics.bytes() +
               anchors.bytes() + text.n + rpool.n;
    }

    ReadStatus room() { return j->no_room(); }

    bool put(ReadVec<char>& v, uint32_t c)
    {
        char u[4];
        uint32_t k = utf8_emit(c, u);
        return v.append(*a, u, k);
    }

    bool rehash(uint32_t n)
    {
        ReadVec<uint32_t> s;
        if (!s.reserve(*a, n))
            return false;
        s.n = n;
        memset(s.p, 0, s.bytes());
        for (uint32_t i = 0; i < styles.n; i++) {
            uint64_t h = hash64(std::string_view((const char*)&styles[i], sizeof(BlobStyle)));
            uint32_t k = (uint32_t)h & (n - 1);
            while (s[k])
                k = (k + 1) & (n - 1);
            s[k] = i + 1;
        }
        slots = s;
        return true;
    }

    bool style_row(const BlobStyle& s, uint32_t& row)
    {
        if ((styles.n + 1) * 2 > slots.n && !rehash(slots.n ? slots.n * 2 : 64))
            return false;
        uint32_t mask = slots.n - 1;
        uint64_t h = hash64(std::string_view((const char*)&s, sizeof s));
        for (uint32_t k = (uint32_t)h & mask;; k = (k + 1) & mask) {
            uint32_t v = slots[k];
            if (!v) {
                if (!styles.push(*a, s))
                    return false;
                slots[k] = styles.n;
                row = styles.n - 1;
                return true;
            }
            if (memcmp(&styles[v - 1], &s, sizeof s) == 0) {
                row = v - 1;
                return true;
            }
        }
    }

    uint32_t block_row() const
    {
        for (uint32_t k = d; k > 0; k--)
            if (fr[k - 1].block)
                return fr[k - 1].row;
        return d ? fr[d - 1].row : 0;
    }

    ReadStatus lead(uint64_t src)
    {
        if (!cont)
            return ReadStatus::Ok;
        cont = false;
        BlobBlock k;
        k.text = text.n;
        k.src = (uint32_t)src;
        k.style = block_row();
        k.kind = (uint8_t)ReadBlock::Para;
        return blocks.push(*a, k) ? ReadStatus::Ok : room();
    }

    void line_start()
    {
        ws.pend = ws.nl = false;
        ws.start = true;
    }

    ReadStatus elem_key(CssElem& e, std::string_view name)
    {
        e = CssElem{};
        e.type = type_key(name);
        std::string_view cls;
        if (!x.attr("class", cls))
            return ReadStatus::Ok;
        size_t i = 0;
        while (i < cls.size()) {
            while (i < cls.size() && ascii_space((uint8_t)cls[i]))
                i++;
            size_t s = i;
            while (i < cls.size() && !ascii_space((uint8_t)cls[i]))
                i++;
            if (i == s)
                continue;
            uint32_t k = class_key(cls.substr(s, i - s));
            bool seen = false;
            for (uint8_t c = 0; c < e.ncls && !seen; c++)
                seen = e.cls[c] == k;
            if (seen)
                continue;
            if (e.ncls == kClassAttrMax)
                return j->refuse(ReadPart::Css, ReadWhy::Classes);
            e.cls[e.ncls++] = k;
        }
        return ReadStatus::Ok;
    }

    ReadStatus inline_decls(const char* s, uint32_t n, uint32_t& k)
    {
        k = 0;
        if (!n)
            return ReadStatus::Ok;
        memcpy(inl_buf, s, n);
        return css_inline(*j, inl_buf, n, inl, k);
    }

    ReadStatus image_item(std::string_view href, int32_t& item)
    {
        item = -1;
        char name[kZipNameMax];
        uint32_t nn = 0;
        uint64_t frag = 0;
        if (href_zip(base, href, name, nn, frag, false) != Href::Ok)
            return ReadStatus::Ok;
        int e = b->zip.find(std::string_view(name, nn));
        if (e == kZipIo)
            return ReadStatus::Io;
        if (e < 0 || !b->item_of[(uint32_t)e])
            return ReadStatus::Ok;
        uint32_t it = b->item_of[(uint32_t)e] - 1u;
        Media m = b->items[it].media;
        if ((m == Media::Jpeg || m == Media::Png) && b->row_of[it])
            item = (int32_t)it;
        return ReadStatus::Ok;
    }

    ReadStatus add_pic(int32_t item, uint32_t row, uint64_t src)
    {
        if (item < 0 || pics.n >= kInlineImagesMax)
            return ReadStatus::Ok;
        ReadStatus s = lead(src);
        if (s != ReadStatus::Ok)
            return s;
        BlobPic p;
        p.text = text.n;
        p.entry = b->row_of[(uint32_t)item] - 1u;
        p.style = row;
        p.src = (uint32_t)src;
        ws.start = false;
        return pics.push(*a, p) ? ReadStatus::Ok : room();
    }

    ReadStatus link()
    {
        std::string_view rel, href, media;
        x.attr("rel", rel);
        if (!word_in(rel, "stylesheet") || word_in(rel, "alternate"))
            return ReadStatus::Ok;
        if (++links > kDocLinks)
            return j->refuse(ReadPart::Css, ReadWhy::Links);
        if (x.attr("media", media) && !css_media_ok(media))
            return ReadStatus::Ok;
        if (!x.attr("href", href))
            return ReadStatus::Ok;
        char name[kZipNameMax];
        uint32_t nn = 0;
        uint64_t frag = 0;
        if (href_zip(base, href, name, nn, frag, false) != Href::Ok)
            return ReadStatus::Ok;
        int e = b->zip.find(std::string_view(name, nn));
        if (e == kZipIo)
            return ReadStatus::Io;
        for (uint32_t k = 0; k < b->sheets.n && e >= 0; k++)
            if (b->items[b->sheets[k]].entry == e) {
                if (book_pos[k] < 0)
                    book_pos[k] = next_pos++;
                break;
            }
        return ReadStatus::Ok;
    }

    ReadStatus style_end()
    {
        in_style = false;
        if (!style_ok || !sheet_n)
            return ReadStatus::Ok;
        uint32_t before = doc.rules.n;
        uint16_t id = (uint16_t)doc_pos.n;
        ReadStatus s = doc.add(*j, *a, count, sheet, sheet_n, id);
        if (s != ReadStatus::Ok)
            return s;
        if (doc.rules.n > before && !doc_pos.push(*a, next_pos++))
            return room();
        return ReadStatus::Ok;
    }

    ReadStatus cascade(const HtmlKind* k, const char* inl_src, uint32_t inl_n, bool& hidden, uint32_t& row)
    {
        CssDecl ua[4];
        uint32_t nua = ua_for(k, ua), ninl = 0;
        ReadStatus s = inline_decls(inl_src, inl_n, ninl);
        if (s != ReadStatus::Ok)
            return s;
        s = cas.style(*j, el, d, ua, nua, inl, ninl, d ? st[d - 1] : root, st[d], hidden);
        if (s != ReadStatus::Ok)
            return s;
        if (!hidden && !style_row(st[d], row))
            return room();
        return ReadStatus::Ok;
    }

    void push(uint32_t row, uint16_t flags, bool block)
    {
        fr[d].row = row;
        fr[d].flags = flags;
        fr[d].block = block ? 1 : 0;
        d++;
    }

    ReadStatus body_start()
    {
        doc.seal();
        if (!cas.init(*a, &b->css, book_pos, &doc, doc_pos.p))
            return room();
        phase = HtmlPhase::Body;
        cont = true;
        ws = HtmlSpace{};
        if (!has_html)
            return ReadStatus::Ok;
        el[0] = html_el;
        bool hidden = false;
        uint32_t row = 0;
        ReadStatus s = cascade(kind_of("html"), html_style, html_style_n, hidden, row);
        if (s != ReadStatus::Ok)
            return s;
        if (hidden) {
            drop = 1;
            return ReadStatus::Ok;
        }
        push(row, kElHtml, true);
        return ReadStatus::Ok;
    }

    ReadStatus anchor(uint64_t src)
    {
        std::string_view id;
        if (!x.attr("id", id) || trim_space(id).empty())
            return ReadStatus::Ok;
        BlobAnchor an;
        an.id = hash64(trim_space(id));
        an.text = text.n;
        an.src = (uint32_t)src;
        return anchors.push(*a, an) ? ReadStatus::Ok : room();
    }

    ReadStatus svg_open(uint32_t row, uint64_t src)
    {
        svg = 1;
        svg_n = 0;
        svg_row = row;
        svg_src = src;
        svg_item = -1;
        svg_bad = false;
        std::string_view vb;
        if (!x.attr("viewBox", vb))
            return ReadStatus::Ok;
        double v[4];
        int n = 0;
        size_t i = 0;
        while (i < vb.size()) {
            if (ascii_space((uint8_t)vb[i]) || vb[i] == ',') {
                i++;
                continue;
            }
            if (n == 4 || !css_number(vb, i, v[n])) {
                svg_bad = true;
                return ReadStatus::Ok;
            }
            n++;
        }
        if (n != 4 || v[2] <= 0 || v[3] <= 0)
            svg_bad = true;
        return ReadStatus::Ok;
    }

    ReadStatus svg_child(bool start)
    {
        if (svg == 1 && !svg_n && x.local() == "image") {
            std::string_view h;
            x.attr_local("href", h);
            ReadStatus s = image_item(h, svg_item);
            if (s != ReadStatus::Ok)
                return s;
            svg_n = 1;
        } else {
            svg_bad = true;
        }
        if (start)
            svg++;
        return ReadStatus::Ok;
    }

    ReadStatus open_tag(bool start)
    {
        std::string_view ln = x.local();
        uint64_t src = x.at();
        if (drop) {
            if (start)
                drop++;
            return ReadStatus::Ok;
        }
        if (svg)
            return svg_child(start);
        const HtmlKind* k = kind_of(ln);
        uint16_t f = k ? k->f : 0;
        if (f & kElDrop) {
            if (start)
                drop = 1;
            return ReadStatus::Ok;
        }
        if (d >= kXmlDepth)
            return j->refuse(ReadPart::Xml, ReadWhy::Depth);
        ReadStatus s = elem_key(el[d], ln);
        if (s != ReadStatus::Ok)
            return s;
        std::string_view sty;
        x.attr("style", sty);
        bool hidden = false;
        uint32_t row = 0;
        s = cascade(k, sty.data(), (uint32_t)sty.size(), hidden, row);
        if (s != ReadStatus::Ok)
            return s;
        if (hidden) {
            if (start)
                drop = 1;
            return ReadStatus::Ok;
        }
        if (!in_rt && (s = anchor(src)) != ReadStatus::Ok)
            return s;
        if (f & kElSvg) {
            if (start && !in_rt)
                return svg_open(row, src);
            if (start)
                drop = 1;
            return ReadStatus::Ok;
        }
        if (in_rt && (f & (kElBr | kElHr | kElImg))) {
            if (start)
                push(row, f, false);
            return ReadStatus::Ok;
        }
        bool block = st[d].display != (uint8_t)ReadDisplay::Inline;
        if (f & kElBr) {
            if ((s = lead(src)) != ReadStatus::Ok)
                return s;
            line_start();
            BlobSpan sp;
            sp.start = text.n;
            sp.style = row;
            sp.src = (uint32_t)src;
            if (!put(text, '\n'))
                return room();
            sp.end = text.n;
            if (!spans.push(*a, sp))
                return room();
        } else if (f & kElHr) {
            BlobBlock bk;
            bk.text = text.n;
            bk.src = (uint32_t)src;
            bk.style = row;
            bk.kind = (uint8_t)ReadBlock::Rule;
            if (!blocks.push(*a, bk))
                return room();
            cont = true;
            line_start();
        } else if (f & kElImg) {
            std::string_view h;
            int32_t item = -1;
            if (x.attr("src", h) && (s = image_item(h, item)) != ReadStatus::Ok)
                return s;
            if ((s = add_pic(item, row, src)) != ReadStatus::Ok)
                return s;
        } else if (block && !(f & (kElHtml | kElBody))) {
            BlobBlock bk;
            bk.text = text.n;
            bk.src = (uint32_t)src;
            bk.style = row;
            bk.kind = (uint8_t)((f & kElHeading)                                     ? ReadBlock::Head
                                : st[d].display == (uint8_t)ReadDisplay::ListItem ? ReadBlock::Item
                                                                                   : ReadBlock::Para);
            bk.level = (f & kElHeading) ? k->level : 0;
            if (!blocks.push(*a, bk))
                return room();
            cont = !start;
            line_start();
        } else if (block) {
            cont = true;
            line_start();
        }
        if (!start)
            return ReadStatus::Ok;
        if ((f & kElRuby) && ruby_frame < 0 && !in_rt) {
            ruby_frame = (int32_t)d;
            base_at = text.n;
        } else if ((f & kElRb) && ruby_frame >= 0 && !in_rt) {
            base_at = text.n;
        } else if ((f & kElRt) && ruby_frame >= 0 && !in_rt) {
            rt_frame = (int32_t)d;
            rt_base = base_at;
            rt_base_end = text.n;
            ruby_at = rpool.n;
            rws = HtmlSpace{};
            in_rt = true;
        }
        push(row, f, block && !(f & (kElBr | kElHr | kElImg)));
        return ReadStatus::Ok;
    }

    ReadStatus rt_end()
    {
        in_rt = false;
        rt_frame = -1;
        uint32_t n = rpool.n - ruby_at;
        if (n > kShownMax) {
            n = kShownMax;
            while (n > 0 && ((uint8_t)rpool[ruby_at + n] & 0xC0) == 0x80)
                n--;
            rpool.n = ruby_at + n;
        }
        if (n && rt_base_end > rt_base) {
            BlobRuby r;
            r.base = rt_base;
            r.base_end = rt_base_end;
            r.ruby = ruby_at;
            r.ruby_end = ruby_at + n;
            if (!rubies.push(*a, r))
                return room();
        }
        base_at = text.n;
        return ReadStatus::Ok;
    }

    ReadStatus close_tag()
    {
        if (drop) {
            drop--;
            return ReadStatus::Ok;
        }
        if (svg) {
            if (--svg)
                return ReadStatus::Ok;
            if (!svg_bad && svg_n == 1)
                return add_pic(svg_item, svg_row, svg_src);
            return ReadStatus::Ok;
        }
        if (!d)
            return ReadStatus::Ok;
        HtmlFrame& f = fr[d - 1];
        if (in_rt && rt_frame == (int32_t)(d - 1)) {
            ReadStatus s = rt_end();
            if (s != ReadStatus::Ok)
                return s;
        }
        if (ruby_frame == (int32_t)(d - 1)) {
            ruby_frame = -1;
            in_rt = false;
        }
        if (f.block) {
            cont = true;
            line_start();
        }
        d--;
        if (f.flags & kElBody)
            phase = HtmlPhase::Post;
        return ReadStatus::Ok;
    }

    ReadStatus ruby_text(std::string_view t)
    {
        const uint8_t* p = (const uint8_t*)t.data();
        const uint8_t* e = p + t.size();
        while (p < e) {
            uint32_t c = utf8_take(p, e);
            if (space_cp(c)) {
                rws.pend = true;
                continue;
            }
            if (hidden_cp(c))
                continue;
            if (rws.pend && !rws.start && !put(rpool, ' '))
                return room();
            rws.pend = false;
            rws.start = false;
            if (!put(rpool, c))
                return room();
        }
        return ReadStatus::Ok;
    }

    ReadStatus body_text(std::string_view t, uint64_t src)
    {
        if (drop || svg)
            return ReadStatus::Ok;
        if (in_rt)
            return ruby_text(t);
        const uint8_t* p = (const uint8_t*)t.data();
        const uint8_t* e = p + t.size();
        uint32_t start = 0;
        bool opened = false;
        while (p < e) {
            uint32_t c = utf8_take(p, e);
            if (space_cp(c)) {
                ws.pend = true;
                if (c == '\n')
                    ws.nl = true;
                continue;
            }
            if (hidden_cp(c))
                continue;
            if (!opened) {
                ReadStatus s = lead(src);
                if (s != ReadStatus::Ok)
                    return s;
                start = text.n;
                opened = true;
            }
            if (ws.pend) {
                if (!ws.start && !(ws.nl && wide(ws.prev) && wide(c)) && !put(text, ' '))
                    return room();
                ws.pend = ws.nl = false;
            }
            if (!put(text, c))
                return room();
            ws.prev = c;
            ws.start = false;
        }
        if (!opened || text.n == start)
            return ReadStatus::Ok;
        BlobSpan sp;
        sp.start = start;
        sp.end = text.n;
        sp.style = d ? fr[d - 1].row : 0;
        sp.src = (uint32_t)src;
        return spans.push(*a, sp) ? ReadStatus::Ok : room();
    }

    ReadStatus head_tag(XmlTok t)
    {
        std::string_view ln = x.local();
        if (t == XmlTok::End) {
            if (in_style && ln == "style")
                return style_end();
            if (ln == "head")
                phase = HtmlPhase::Pre;
            return ReadStatus::Ok;
        }
        if (ln == "link")
            return link();
        if (ln == "style" && t == XmlTok::Start) {
            std::string_view media;
            if (!sheet && !(sheet = (char*)a->alloc(kCssSheetMax)))
                return room();
            in_style = true;
            style_ok = !x.attr("media", media) || css_media_ok(media);
            sheet_n = 0;
        }
        return ReadStatus::Ok;
    }

    ReadStatus pre_tag(XmlTok t)
    {
        std::string_view ln = x.local();
        if (t == XmlTok::End)
            return ReadStatus::Ok;
        if (ln == "head" && t == XmlTok::Start) {
            phase = HtmlPhase::Head;
            return ReadStatus::Ok;
        }
        if (ln == "html" && !has_html) {
            ReadStatus s = elem_key(html_el, ln);
            if (s != ReadStatus::Ok)
                return s;
            std::string_view sty;
            x.attr("style", sty);
            html_style_n = (uint32_t)sty.size();
            if (html_style_n)
                memcpy(html_style, sty.data(), html_style_n);
            has_html = true;
            return ReadStatus::Ok;
        }
        if (ln == "body") {
            ReadStatus s = body_start();
            if (s != ReadStatus::Ok)
                return s;
            return open_tag(t == XmlTok::Start);
        }
        return ReadStatus::Ok;
    }

    ReadStatus token(XmlTok t)
    {
        if (t == XmlTok::Text) {
            if (phase == HtmlPhase::Head && in_style) {
                std::string_view s = x.text();
                if (sheet_n + s.size() > kCssSheetMax)
                    return j->refuse(ReadPart::Css, ReadWhy::Sheet);
                if (css_bytes + s.size() > kCssBookMax)
                    return j->refuse(ReadPart::Css, ReadWhy::Book);
                memcpy(sheet + sheet_n, s.data(), s.size());
                sheet_n += (uint32_t)s.size();
                css_bytes += (uint32_t)s.size();
                return ReadStatus::Ok;
            }
            return phase == HtmlPhase::Body ? body_text(x.text(), x.at()) : ReadStatus::Ok;
        }
        if (phase == HtmlPhase::Head)
            return head_tag(t);
        if (phase == HtmlPhase::Pre)
            return pre_tag(t);
        if (phase == HtmlPhase::Post)
            return ReadStatus::Ok;
        return t == XmlTok::End ? close_tag() : open_tag(t == XmlTok::Start);
    }

    ReadStatus setup(uint32_t entry)
    {
        char* nb = (char*)a->alloc(kZipNameMax);
        uint32_t nn = 0;
        if (!nb)
            return room();
        if (!b->zip.name(entry, nb, nn))
            return ReadStatus::Io;
        base = std::string_view(nb, nn);
        uint32_t ns = b->css.sheets ? b->css.sheets : 1;
        book_pos = (int16_t*)a->alloc((size_t)ns * sizeof(int16_t));
        fr = (HtmlFrame*)a->alloc((size_t)(kXmlDepth + 1) * sizeof(HtmlFrame));
        el = (CssElem*)a->alloc((size_t)(kXmlDepth + 1) * sizeof(CssElem));
        st = (BlobStyle*)a->alloc((size_t)(kXmlDepth + 1) * sizeof(BlobStyle));
        html_style = (char*)a->alloc(kStyleAttrMax);
        inl_buf = (char*)a->alloc(kStyleAttrMax);
        inl = (CssDecl*)a->alloc(kCssDeclsMax * sizeof(CssDecl));
        if (!book_pos || !fr || !el || !st || !html_style || !inl_buf || !inl || !x.init(*a))
            return room();
        for (uint32_t i = 0; i < ns; i++)
            book_pos[i] = -1;
        count = b->count;
        css_bytes = b->css_bytes;
        return ReadStatus::Ok;
    }

    ReadStatus run(uint32_t entry)
    {
        ReadStatus s = setup(entry);
        if (s == ReadStatus::Ok)
            s = zr.open(*j, b->zip, entry, kXhtmlMax, ReadPart::Size);
        if (s != ReadStatus::Ok)
            return s;
        uint32_t u = b->zip.at(entry).usize;
        if (!text.exact(*a, (uint32_t)(u < kRunsMax ? u : kRunsMax)))
            return room();
        x.begin();
        for (;;) {
            XmlTok t;
            s = read_pull(*j, zr, x, t);
            if (s != ReadStatus::Ok)
                return s;
            if (t == XmlTok::Done)
                return ReadStatus::Ok;
            if ((s = token(t)) != ReadStatus::Ok)
                return s;
            if (bytes() > kRunsMax)
                return j->refuse(ReadPart::Size, ReadWhy::Runs);
        }
    }

    ReadStatus sizes()
    {
        int64_t end = ReadJob::cpu_now() + kImageHeadsNs;
        for (uint32_t i = 0; i < pics.n; i++) {
            BlobPic& p = pics[i];
            uint32_t k = 0;
            while (k < i && pics[k].entry != p.entry)
                k++;
            if (k < i) {
                p.w = pics[k].w;
                p.h = pics[k].h;
            } else if (ReadJob::cpu_now() < end) {
                const EpubItem& it = b->items[b->rows[p.entry]];
                image_size(*j, zr, b->zip, (uint32_t)it.entry, it.media == Media::Png, p.w, p.h);
                if (j->first && j->why == ReadWhy::Arena)
                    return room();
            }
        }
        return ReadStatus::Ok;
    }

    ReadStatus emit(BlobOut& out)
    {
        for (uint32_t i = 0; i < rubies.n; i++) {
            rubies[i].ruby += text.n;
            rubies[i].ruby_end += text.n;
        }
        if (!out.rows(kBlobStyle, styles.p, styles.n) || !out.rows(kBlobSpan, spans.p, spans.n) ||
            !out.rows(kBlobBlock, blocks.p, blocks.n) || !out.rows(kBlobRuby, rubies.p, rubies.n) ||
            !out.rows(kBlobPic, pics.p, pics.n) || !out.rows(kBlobAnchor, anchors.p, anchors.n) ||
            !out.text(text.p, text.n) || !out.pool(rpool.p, rpool.n))
            return j->refuse(ReadPart::Size, ReadWhy::Runs);
        return ReadStatus::Ok;
    }
};

}

ReadStatus read_item(ReadJob& j, uint32_t spine, BlobOut& out)
{
    EpubBook& b = epub_book();
    if (!b.ready)
        return j.refuse(ReadPart::Opf, ReadWhy::Package);
    if (spine >= b.spine.n)
        return j.refuse(ReadPart::Opf, ReadWhy::Spine);
    const EpubItem& it = b.items[b.spine[spine].item];
    if (it.media != Media::Xhtml)
        return ReadStatus::Ok;
    HtmlBuild* w = (HtmlBuild*)j.work->alloc(sizeof(HtmlBuild));
    if (!w)
        return j.no_room();
    new (w) HtmlBuild();
    w->j = &j;
    w->b = &b;
    w->a = j.work;
    ReadStatus s = w->run((uint32_t)it.entry);
    if (s == ReadStatus::Ok)
        s = w->sizes();
    if (s == ReadStatus::Ok)
        s = w->emit(out);
    return s;
}

}
