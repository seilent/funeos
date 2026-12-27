#include "opf.h"

#include <algorithm>
#include <cstring>

#include "../lib/util.h"
#include "helper.h"
#include "text.h"

namespace fd {

namespace {

EpubBook g_book;

constexpr uint8_t kSpineUnset = 0x80;

struct OpfId {
    uint64_t id;
    uint32_t item;
};

struct NcxPoint {
    Shown label;
    uint32_t src = 0, src_n = 0;
    int32_t parent = -1, self = -1;
    bool made = false;
};

ReadStatus open_doc(ReadJob& j, const EpubBook& b, ZipRead& zr, Xml& x, uint32_t entry, uint32_t cap)
{
    ReadStatus st = zr.open(j, b.zip, entry, cap, ReadPart::Opf);
    if (st != ReadStatus::Ok)
        return st;
    x.begin();
    return ReadStatus::Ok;
}

ReadStatus find_entry(const EpubBook& b, std::string_view base, std::string_view href, bool self, int& entry,
                      uint64_t& frag)
{
    char name[kZipNameMax];
    uint32_t nn = 0;
    entry = kZipNone;
    frag = 0;
    if (href_zip(base, href, name, nn, frag, self) != Href::Ok)
        return ReadStatus::Ok;
    entry = b.zip.find(std::string_view(name, nn));
    return entry == kZipIo ? ReadStatus::Io : ReadStatus::Ok;
}

bool pool_put(Arena& a, EpubBook& b, const Shown& s, EpubText& t)
{
    t.at = b.pool.n;
    t.len = s.n;
    return b.pool.append(a, s.b, s.n);
}

ReadStatus container_read(ReadJob& j, EpubBook& b, ZipRead& zr, Xml& x)
{
    int e = b.zip.find("META-INF/container.xml");
    if (e == kZipIo)
        return ReadStatus::Io;
    if (e < 0)
        return j.refuse(ReadPart::Opf, ReadWhy::Container);
    ReadStatus st = zr.open(j, b.zip, (uint32_t)e, kContainerMax, ReadPart::Opf);
    if (st != ReadStatus::Ok)
        return st;
    x.begin();
    char path[kXmlValue];
    uint32_t pn = 0;
    bool any = false, typed = false;
    for (;;) {
        XmlTok t;
        st = read_pull(j, zr, x, t);
        if (st != ReadStatus::Ok)
            return st;
        if (t == XmlTok::Done)
            break;
        if ((t != XmlTok::Start && t != XmlTok::Empty) || x.local() != "rootfile" || typed)
            continue;
        std::string_view fp, mt;
        if (!x.attr("full-path", fp) || fp.empty())
            continue;
        x.attr("media-type", mt);
        bool pkg = ascii_ieq(trim_space(mt), "application/oebps-package+xml");
        if (any && !pkg)
            continue;
        memcpy(path, fp.data(), fp.size());
        pn = (uint32_t)fp.size();
        any = true;
        typed = pkg;
    }
    if (!any)
        return j.refuse(ReadPart::Opf, ReadWhy::Rootfile);
    uint64_t frag = 0;
    if (href_zip("", std::string_view(path, pn), b.opf_name, b.opf_len, frag, false) != Href::Ok)
        return j.refuse(ReadPart::Opf, ReadWhy::Rootfile);
    e = b.zip.find(std::string_view(b.opf_name, b.opf_len));
    if (e == kZipIo)
        return ReadStatus::Io;
    if (e < 0)
        return j.refuse(ReadPart::Opf, ReadWhy::Rootfile);
    b.opf = e;
    return ReadStatus::Ok;
}

ReadStatus encryption_read(ReadJob& j, EpubBook& b, ZipRead& zr, Xml& x)
{
    int e = b.zip.find("META-INF/encryption.xml");
    if (e == kZipIo)
        return ReadStatus::Io;
    if (e < 0)
        return ReadStatus::Ok;
    ReadStatus st = open_doc(j, b, zr, x, (uint32_t)e, kContainerMax);
    if (st != ReadStatus::Ok)
        return st;
    for (;;) {
        XmlTok t;
        st = read_pull(j, zr, x, t);
        if (st != ReadStatus::Ok)
            return st;
        if (t == XmlTok::Done)
            return ReadStatus::Ok;
        if (t != XmlTok::Start && t != XmlTok::Empty)
            continue;
        if (x.local() == "CipherReference") {
            std::string_view uri;
            x.attr("URI", uri);
            int e = kZipNone;
            uint64_t frag = 0;
            st = find_entry(b, "", uri, false, e, frag);
            if (st != ReadStatus::Ok)
                return st;
            if (e < 0 || b.sealed.n == kManifestMax)
                return j.refuse(ReadPart::Opf, ReadWhy::Drm);
            if (!b.sealed.push(*j.book, e))
                return j.no_room();
            continue;
        }
        if (x.local() != "EncryptionMethod")
            continue;
        std::string_view alg;
        x.attr("Algorithm", alg);
        alg = trim_space(alg);
        if (alg != "http://www.idpf.org/2008/embedding" && alg != "http://ns.adobe.com/pdf/enc#RC")
            return j.refuse(ReadPart::Opf, ReadWhy::Drm);
    }
}

ReadStatus book_begin(ReadJob& j, EpubBook& b, ZipRead& zr, Xml& x)
{
    b = EpubBook{};
    ReadStatus st = b.zip.open(j, *j.book);
    if (st != ReadStatus::Ok)
        return st;
    if (!x.init(*j.work))
        return j.no_room();
    st = encryption_read(j, b, zr, x);
    if (st != ReadStatus::Ok)
        return st;
    return container_read(j, b, zr, x);
}

ReadStatus opf_read(ReadJob& j, EpubBook& b, Arena& keep, ZipRead& zr, Xml& x, bool shelf)
{
    ReadStatus st = open_doc(j, b, zr, x, (uint32_t)b.opf, kOpfMax);
    if (st != ReadStatus::Ok)
        return st;
    std::string_view base(b.opf_name, b.opf_len);
    enum Cap { None, Title, Creator, Lang, Ident, Layout, Caps };
    Shown cap[Caps];
    cap[Lang].cap = kLangField;
    bool got[Caps] = {};
    Cap capping = None;
    uint32_t cap_depth = 0;
    uint64_t uid = 0, cover_id = 0, ncx_id = 0;
    bool has_uid = false, has_cover_id = false, has_ncx = false, seen = false;
    bool in_meta = false, in_manifest = false, in_spine = false, ids_sorted = false;
    ReadVec<OpfId> ids;
    for (;;) {
        XmlTok t;
        st = read_pull(j, zr, x, t);
        if (st != ReadStatus::Ok)
            return st;
        if (t == XmlTok::Done)
            break;
        if (t == XmlTok::Text) {
            if (capping != None)
                cap[capping].add(x.text());
            continue;
        }
        std::string_view ln = x.local();
        if (t == XmlTok::End) {
            if (capping != None && x.depth() + 1 == cap_depth) {
                got[capping] = true;
                capping = None;
            }
            if (ln == "metadata")
                in_meta = false;
            else if (ln == "manifest")
                in_manifest = false;
            else if (ln == "spine")
                in_spine = false;
            continue;
        }
        bool start = t == XmlTok::Start;
        std::string_view v;
        if (ln == "package") {
            seen = true;
            if (x.attr("unique-identifier", v)) {
                uid = hash64(trim_space(v));
                has_uid = true;
            }
            continue;
        }
        if (ln == "metadata") {
            in_meta = start;
            continue;
        }
        if (ln == "manifest") {
            in_manifest = start;
            continue;
        }
        if (ln == "spine") {
            in_spine = start;
            if (x.attr("page-progression-direction", v)) {
                if (ascii_ieq(trim_space(v), "rtl"))
                    b.meta.pdir = ReadDir::Rtl;
                else if (ascii_ieq(trim_space(v), "ltr"))
                    b.meta.pdir = ReadDir::Ltr;
            }
            if (x.attr("toc", v)) {
                ncx_id = hash64(trim_space(v));
                has_ncx = true;
            }
            if (!ids_sorted) {
                std::sort(ids.p, ids.p + ids.n, [](const OpfId& p, const OpfId& q) { return p.id < q.id; });
                for (uint32_t i = 1; i < ids.n; i++)
                    if (ids[i].id == ids[i - 1].id)
                        return j.refuse(ReadPart::Opf, ReadWhy::Manifest);
                ids_sorted = true;
            }
            continue;
        }
        if (in_meta) {
            if (capping != None)
                continue;
            Cap c = None;
            if (ascii_ieq(ln, "title"))
                c = Title;
            else if (ascii_ieq(ln, "creator"))
                c = Creator;
            else if (ascii_ieq(ln, "language"))
                c = Lang;
            else if (ascii_ieq(ln, "identifier") && has_uid && x.attr("id", v) && hash64(trim_space(v)) == uid)
                c = Ident;
            else if (ascii_ieq(ln, "meta")) {
                std::string_view name, content, prop;
                x.attr("name", name);
                x.attr("content", content);
                x.attr("property", prop);
                if (ascii_ieq(trim_space(name), "cover") && !content.empty()) {
                    cover_id = hash64(trim_space(content));
                    has_cover_id = true;
                } else if (ascii_ieq(trim_space(name), "primary-writing-mode")) {
                    std::string_view m = trim_space(content);
                    if (ascii_ieq(m, "vertical-rl") || ascii_ieq(m, "vertical-lr"))
                        b.meta.mode = ReadMode::Vertical;
                    else if (ascii_ieq(m, "horizontal-tb"))
                        b.meta.mode = ReadMode::Horizontal;
                } else if (trim_space(prop) == "rendition:layout") {
                    c = Layout;
                }
            }
            if (c != None && start && !got[c]) {
                capping = c;
                cap_depth = x.depth();
            }
            continue;
        }
        if (in_manifest && ln == "item") {
            if (ids_sorted || b.items.n == kManifestMax)
                return j.refuse(ReadPart::Opf, ReadWhy::Manifest);
            std::string_view id, href, mt, props;
            x.attr("id", id);
            x.attr("href", href);
            x.attr("media-type", mt);
            x.attr("properties", props);
            id = trim_space(id);
            if (id.empty())
                return j.refuse(ReadPart::Opf, ReadWhy::Manifest);
            EpubItem it;
            it.id = hash64(id);
            it.media = media_of(mt);
            if (word_in(props, "nav"))
                it.props |= kItemNav;
            if (word_in(props, "cover-image"))
                it.props |= kItemCover;
            int e = kZipNone;
            uint64_t frag = 0;
            st = find_entry(b, base, href, false, e, frag);
            if (st != ReadStatus::Ok)
                return st;
            it.entry = e;
            if (!ids.push(*j.work, OpfId{it.id, b.items.n}) || !b.items.push(keep, it))
                return j.no_room();
            continue;
        }
        if (in_spine && ln == "itemref" && !shelf) {
            if (b.spine.n == kSpineMax)
                return j.refuse(ReadPart::Opf, ReadWhy::Spine);
            std::string_view idref, linear, props;
            x.attr("idref", idref);
            x.attr("linear", linear);
            x.attr("properties", props);
            uint64_t want = hash64(trim_space(idref));
            const OpfId* hit = std::lower_bound(ids.p, ids.p + ids.n, want,
                                                [](const OpfId& k, uint64_t w) { return k.id < w; });
            if (hit == ids.p + ids.n || hit->id != want || b.items[hit->item].entry < 0 ||
                (b.items[hit->item].media != Media::Xhtml && b.items[hit->item].media != Media::Svg))
                continue;
            EpubSpine sp;
            sp.item = (uint16_t)hit->item;
            if (!ascii_ieq(trim_space(linear), "no"))
                sp.flags |= kSpineLinear;
            if (word_in(props, "rendition:layout-pre-paginated"))
                sp.flags |= kSpineFixed;
            else if (!word_in(props, "rendition:layout-reflowable"))
                sp.flags |= kSpineUnset;
            if (!b.spine.push(keep, sp))
                return j.no_room();
            continue;
        }
    }
    if (!seen)
        return j.refuse(ReadPart::Opf, ReadWhy::Package);
    b.meta.fixed = got[Layout] && ascii_ieq(cap[Layout].view(), "pre-paginated") ? 1 : 0;
    for (uint32_t i = 0; i < b.spine.n; i++) {
        EpubSpine& sp = b.spine[i];
        if (sp.flags & kSpineUnset) {
            sp.flags &= (uint8_t)~kSpineUnset;
            if (b.meta.fixed)
                sp.flags |= kSpineFixed;
        }
    }
    if (!pool_put(keep, b, cap[Title], b.meta.title) || !pool_put(keep, b, cap[Creator], b.meta.creator) ||
        !pool_put(keep, b, cap[Lang], b.meta.lang) || !pool_put(keep, b, cap[Ident], b.meta.ident))
        return j.no_room();
    b.meta.cover = -1;
    for (uint32_t i = 0; i < b.items.n && b.meta.cover < 0; i++)
        if (b.items[i].props & kItemCover)
            b.meta.cover = (int32_t)i;
    for (uint32_t i = 0; i < b.items.n && b.meta.cover < 0 && has_cover_id; i++)
        if (b.items[i].id == cover_id)
            b.meta.cover = (int32_t)i;
    if (shelf)
        return ReadStatus::Ok;
    if (!b.spine.n)
        return j.refuse(ReadPart::Opf, ReadWhy::Spine);
    int32_t nav = -1, ncx = -1;
    for (uint32_t i = 0; i < b.items.n && nav < 0; i++)
        if ((b.items[i].props & kItemNav) && b.items[i].media == Media::Xhtml && b.items[i].entry >= 0)
            nav = (int32_t)i;
    for (uint32_t i = 0; i < b.items.n && ncx < 0; i++)
        if (b.items[i].media == Media::Ncx && b.items[i].entry >= 0 && has_ncx && b.items[i].id == ncx_id)
            ncx = (int32_t)i;
    for (uint32_t i = 0; i < b.items.n && ncx < 0; i++)
        if (b.items[i].media == Media::Ncx && b.items[i].entry >= 0)
            ncx = (int32_t)i;
    b.meta.toc = nav >= 0 ? ReadNav::Nav : ncx >= 0 ? ReadNav::Ncx : ReadNav::None;
    b.meta.toc_item = nav >= 0 ? nav : ncx;
    b.meta.ncx_item = nav >= 0 ? ncx : -1;
    return ReadStatus::Ok;
}

ReadStatus sealed_fonts(ReadJob& j, const EpubBook& b, uint16_t* item_of)
{
    memset(item_of, 0, (size_t)b.zip.count() * sizeof(uint16_t));
    for (uint32_t i = 0; i < b.items.n; i++)
        if (b.items[i].entry >= 0 && !item_of[(uint32_t)b.items[i].entry])
            item_of[(uint32_t)b.items[i].entry] = (uint16_t)(i + 1);
    for (uint32_t i = 0; i < b.sealed.n; i++) {
        uint16_t k = item_of[(uint32_t)b.sealed[i]];
        if (!k || b.items[k - 1u].media != Media::Font)
            return j.refuse(ReadPart::Opf, ReadWhy::Drm);
    }
    return ReadStatus::Ok;
}

ReadStatus toc_add(ReadJob& j, EpubBook& b, Arena& keep, std::string_view base, std::string_view href,
                   const Shown& label, int32_t parent, const int16_t* spine_of, int32_t& self)
{
    self = -1;
    int e = kZipNone;
    uint64_t frag = 0;
    ReadStatus st = find_entry(b, base, href, true, e, frag);
    if (st != ReadStatus::Ok || e < 0)
        return st;
    uint16_t it = b.item_of[(uint32_t)e];
    if (!it || b.items[it - 1u].media != Media::Xhtml || spine_of[it - 1u] < 0)
        return ReadStatus::Ok;
    if (b.toc.n == kTocMax)
        return j.refuse(ReadPart::Opf, ReadWhy::Toc);
    EpubToc t;
    t.label = b.pool.n;
    t.len = label.n;
    t.frag = frag;
    t.spine = (uint16_t)spine_of[it - 1u];
    t.parent = (int16_t)parent;
    t.depth = parent >= 0 ? b.toc[(uint32_t)parent].depth + 1 : 0;
    if (t.depth >= kTocDepth)
        return j.refuse(ReadPart::Opf, ReadWhy::Deep);
    if (!b.pool.append(keep, label.b, label.n) || !b.toc.push(keep, t))
        return j.no_room();
    self = (int32_t)(b.toc.n - 1);
    return ReadStatus::Ok;
}

ReadStatus nav_read(ReadJob& j, EpubBook& b, Arena& keep, ZipRead& zr, Xml& x, uint32_t entry,
                    const int16_t* spine_of)
{
    char base[kZipNameMax];
    uint32_t bn = 0;
    if (!b.zip.name(entry, base, bn))
        return ReadStatus::Io;
    ReadStatus st = open_doc(j, b, zr, x, entry, kNavMax);
    if (st != ReadStatus::Ok)
        return st;
    struct Li {
        int32_t parent, self;
        bool labeled;
    };
    Li li[kXmlDepth];
    char* href = (char*)j.work->alloc(kXmlValue);
    if (!href)
        return j.no_room();
    uint32_t nli = 0, ol = 0, nav_depth = 0, a_depth = 0, skip_depth = 0, hn = 0;
    bool done = false, in_a = false, has_href = false;
    Shown label;
    for (;;) {
        XmlTok t;
        st = read_pull(j, zr, x, t);
        if (st != ReadStatus::Ok)
            return st;
        if (t == XmlTok::Done)
            break;
        if (!nav_depth) {
            std::string_view ty;
            if (!done && t == XmlTok::Start && x.local() == "nav" && x.attr_local("type", ty) && word_in(ty, "toc"))
                nav_depth = x.depth();
            continue;
        }
        if (t == XmlTok::Text) {
            if (in_a && !skip_depth)
                label.add(x.text());
            continue;
        }
        std::string_view ln = x.local();
        if (t == XmlTok::End) {
            if (x.depth() + 1 == nav_depth) {
                nav_depth = 0;
                done = true;
                continue;
            }
            if (skip_depth && x.depth() + 1 == skip_depth)
                skip_depth = 0;
            if (in_a && x.depth() + 1 == a_depth) {
                in_a = false;
                if (has_href && nli) {
                    st = toc_add(j, b, keep, std::string_view(base, bn), std::string_view(href, hn), label,
                                 li[nli - 1].parent, spine_of, li[nli - 1].self);
                    if (st != ReadStatus::Ok)
                        return st;
                }
            }
            if (ln == "ol" && ol)
                ol--;
            else if (ln == "li" && nli)
                nli--;
            continue;
        }
        if (t != XmlTok::Start)
            continue;
        if (ln == "ol") {
            if (++ol > kTocDepth)
                return j.refuse(ReadPart::Opf, ReadWhy::Deep);
        } else if (ln == "li") {
            if (nli == kXmlDepth)
                return j.refuse(ReadPart::Opf, ReadWhy::Deep);
            int32_t parent = -1;
            if (nli)
                parent = li[nli - 1].self >= 0 ? li[nli - 1].self : li[nli - 1].parent;
            li[nli++] = Li{parent, -1, false};
        } else if ((ln == "a" || ln == "span") && nli && !in_a && !li[nli - 1].labeled) {
            li[nli - 1].labeled = true;
            in_a = true;
            a_depth = x.depth();
            label = Shown{};
            std::string_view h;
            has_href = x.attr("href", h);
            hn = (uint32_t)h.size();
            if (hn)
                memcpy(href, h.data(), hn);
        } else if (in_a && !has_href && ln == "a") {
            std::string_view h;
            if (x.attr("href", h)) {
                has_href = true;
                hn = (uint32_t)h.size();
                if (hn)
                    memcpy(href, h.data(), hn);
            }
        } else if (in_a && (ln == "rt" || ln == "rp") && !skip_depth) {
            skip_depth = x.depth();
        }
    }
    return ReadStatus::Ok;
}

ReadStatus ncx_read(ReadJob& j, EpubBook& b, Arena& keep, ZipRead& zr, Xml& x, uint32_t entry,
                    const int16_t* spine_of)
{
    char base[kZipNameMax];
    uint32_t bn = 0;
    if (!b.zip.name(entry, base, bn))
        return ReadStatus::Io;
    ReadStatus st = open_doc(j, b, zr, x, entry, kNavMax);
    if (st != ReadStatus::Ok)
        return st;
    NcxPoint* fr = (NcxPoint*)j.work->alloc(sizeof(NcxPoint) * kTocDepth);
    char* src = (char*)j.work->alloc((size_t)kXmlValue * kTocDepth);
    if (!fr || !src)
        return j.no_room();
    uint32_t np = 0, map_depth = 0, label_depth = 0;
    auto make = [&](NcxPoint& f) -> ReadStatus {
        f.made = true;
        if (!f.src_n)
            return ReadStatus::Ok;
        return toc_add(j, b, keep, std::string_view(base, bn), std::string_view(src + f.src, f.src_n), f.label,
                       f.parent, spine_of, f.self);
    };
    for (;;) {
        XmlTok t;
        st = read_pull(j, zr, x, t);
        if (st != ReadStatus::Ok)
            return st;
        if (t == XmlTok::Done)
            break;
        if (t == XmlTok::Text) {
            if (label_depth && np)
                fr[np - 1].label.add(x.text());
            continue;
        }
        std::string_view ln = x.local();
        if (t == XmlTok::End) {
            if (label_depth && x.depth() + 1 == label_depth)
                label_depth = 0;
            if (map_depth && x.depth() + 1 == map_depth)
                map_depth = 0;
            if (ln == "navPoint" && np) {
                if (!fr[np - 1].made) {
                    st = make(fr[np - 1]);
                    if (st != ReadStatus::Ok)
                        return st;
                }
                np--;
            }
            continue;
        }
        bool start = t == XmlTok::Start;
        if (!map_depth) {
            if (start && ln == "navMap")
                map_depth = x.depth();
            continue;
        }
        if (ln == "navPoint" && start) {
            if (np == kTocDepth)
                return j.refuse(ReadPart::Opf, ReadWhy::Deep);
            int32_t parent = -1;
            if (np) {
                NcxPoint& top = fr[np - 1];
                if (!top.made) {
                    st = make(top);
                    if (st != ReadStatus::Ok)
                        return st;
                }
                parent = top.self >= 0 ? top.self : top.parent;
            }
            NcxPoint& f = fr[np];
            f = NcxPoint{};
            f.parent = parent;
            f.src = np * kXmlValue;
            np++;
        } else if (ln == "text" && start && np && !fr[np - 1].made && !label_depth) {
            label_depth = x.depth();
        } else if (ln == "content" && np && !fr[np - 1].made) {
            std::string_view s;
            if (x.attr("src", s) && !s.empty()) {
                NcxPoint& f = fr[np - 1];
                f.src_n = (uint32_t)s.size();
                memcpy(src + f.src, s.data(), f.src_n);
            }
        }
    }
    return ReadStatus::Ok;
}

}

Media media_of(std::string_view type)
{
    size_t semi = type.find(';');
    std::string_view t = trim_space(type.substr(0, semi));
    if (ascii_ieq(t, "application/xhtml+xml"))
        return Media::Xhtml;
    if (ascii_ieq(t, "text/css"))
        return Media::Css;
    if (ascii_ieq(t, "image/jpeg") || ascii_ieq(t, "image/jpg"))
        return Media::Jpeg;
    if (ascii_ieq(t, "image/png"))
        return Media::Png;
    if (ascii_ieq(t, "image/gif"))
        return Media::Gif;
    if (ascii_ieq(t, "image/svg+xml"))
        return Media::Svg;
    if (ascii_ieq(t, "application/x-dtbncx+xml"))
        return Media::Ncx;
    if ((t.size() > 5 && ascii_ieq(t.substr(0, 5), "font/")) || ascii_ieq(t, "application/vnd.ms-opentype") ||
        ascii_ieq(t, "application/font-sfnt") || ascii_ieq(t, "application/font-woff") ||
        ascii_ieq(t, "application/x-font-ttf") || ascii_ieq(t, "application/x-font-truetype") ||
        ascii_ieq(t, "application/x-font-otf") || ascii_ieq(t, "application/x-font-opentype") ||
        ascii_ieq(t, "application/x-font-woff"))
        return Media::Font;
    return Media::Other;
}

ReadStatus read_pull(ReadJob& j, ZipRead& zr, Xml& x, XmlTok& t)
{
    for (;;) {
        t = x.next();
        if (t == XmlTok::More) {
            const uint8_t* p = nullptr;
            size_t n = 0;
            ReadStatus st = zr.next(j, p, n);
            if (st != ReadStatus::Ok)
                return st;
            if (n)
                x.feed(p, n);
            else
                x.finish();
            continue;
        }
        if (t == XmlTok::Bad)
            return x.why() == ReadWhy::Arena ? j.no_room() : j.refuse(ReadPart::Xml, x.why());
        if (j.step())
            return ReadStatus::Time;
        return ReadStatus::Ok;
    }
}

ReadStatus read_entry(ReadJob& j, ZipRead& zr, uint8_t* out, uint32_t cap, uint32_t& n)
{
    n = 0;
    for (;;) {
        const uint8_t* p = nullptr;
        size_t k = 0;
        ReadStatus st = zr.next(j, p, k);
        if (st != ReadStatus::Ok)
            return st;
        if (!k)
            return ReadStatus::Ok;
        if (k > cap - n)
            return j.refuse(ReadPart::Inflate, ReadWhy::Long);
        memcpy(out + n, p, k);
        n += (uint32_t)k;
    }
}

size_t epub_blob_bytes(const EpubBook& b)
{
    return sizeof(BlobHead) + sizeof(BlobMeta) + (size_t)b.rows.n * sizeof(BlobEntry) +
           (size_t)b.spine.n * sizeof(BlobSpine) + (size_t)b.toc.n * sizeof(BlobToc) + b.pool.n;
}

EpubBook& epub_book() { return g_book; }

ReadStatus epub_shelf(ReadJob& j, EpubBook& b)
{
    ZipRead zr;
    Xml x;
    ReadStatus st = book_begin(j, b, zr, x);
    if (st == ReadStatus::Ok)
        st = opf_read(j, b, *j.book, zr, x, true);
    if (st != ReadStatus::Ok || !b.sealed.n)
        return st;
    uint16_t* item_of = (uint16_t*)j.work->alloc((size_t)b.zip.count() * sizeof(uint16_t));
    return item_of ? sealed_fonts(j, b, item_of) : j.no_room();
}

ReadStatus epub_open(ReadJob& j, EpubBook& b)
{
    Arena& keep = *j.book;
    ZipRead zr;
    Xml x;
    ReadStatus st = book_begin(j, b, zr, x);
    if (st == ReadStatus::Ok)
        st = opf_read(j, b, keep, zr, x, false);
    if (st != ReadStatus::Ok)
        return st;
    uint64_t total = b.zip.at((uint32_t)b.opf).usize, css = 0;
    for (uint32_t i = 0; i < b.spine.n; i++) {
        const EpubItem& it = b.items[b.spine[i].item];
        uint32_t u = b.zip.at((uint32_t)it.entry).usize;
        if (it.media == Media::Xhtml && u > kXhtmlMax)
            return j.refuse(ReadPart::Size, ReadWhy::Entry);
        total += u;
    }
    for (uint32_t i = 0; i < b.items.n; i++) {
        const EpubItem& it = b.items[i];
        if (it.media != Media::Css || it.entry < 0)
            continue;
        uint32_t u = b.zip.at((uint32_t)it.entry).usize;
        if (u > kCssSheetMax)
            return j.refuse(ReadPart::Css, ReadWhy::Sheet);
        css += u;
    }
    if (css > kCssBookMax)
        return j.refuse(ReadPart::Css, ReadWhy::Book);
    b.css_bytes = (uint32_t)css;
    total += css;
    int32_t toc = b.meta.toc_item, ncx = b.meta.ncx_item;
    if (toc >= 0)
        total += b.zip.at((uint32_t)b.items[(uint32_t)toc].entry).usize;
    if (ncx >= 0)
        total += b.zip.at((uint32_t)b.items[(uint32_t)ncx].entry).usize;
    if (total > kBookTotalMax)
        return j.refuse(ReadPart::Size, ReadWhy::Total);
    if (!b.item_of.reserve(keep, b.zip.count()))
        return j.no_room();
    b.item_of.n = b.zip.count();
    st = sealed_fonts(j, b, b.item_of.p);
    if (st != ReadStatus::Ok)
        return st;
    int16_t* spine_of = (int16_t*)j.work->alloc((size_t)(b.items.n ? b.items.n : 1) * sizeof(int16_t));
    if (!spine_of)
        return j.no_room();
    for (uint32_t i = 0; i < b.items.n; i++)
        spine_of[i] = -1;
    for (uint32_t i = 0; i < b.spine.n; i++)
        if (spine_of[b.spine[i].item] < 0)
            spine_of[b.spine[i].item] = (int16_t)i;
    if (toc >= 0) {
        uint32_t e = (uint32_t)b.items[(uint32_t)toc].entry;
        st = b.meta.toc == ReadNav::Nav ? nav_read(j, b, keep, zr, x, e, spine_of)
                                        : ncx_read(j, b, keep, zr, x, e, spine_of);
        if (st != ReadStatus::Ok)
            return st;
    }
    if (ncx >= 0 && !b.toc.n) {
        b.meta.toc = ReadNav::Ncx;
        b.meta.toc_item = ncx;
        st = ncx_read(j, b, keep, zr, x, (uint32_t)b.items[(uint32_t)ncx].entry, spine_of);
        if (st != ReadStatus::Ok)
            return st;
    }
    uint8_t* sheet = (uint8_t*)j.work->alloc(css ? (size_t)css : 1);
    EpubText* at = (EpubText*)j.work->alloc((size_t)(b.items.n ? b.items.n : 1) * sizeof(EpubText));
    if (!sheet || !at)
        return j.no_room();
    uint32_t used = 0;
    for (uint32_t i = 0; i < b.items.n; i++) {
        const EpubItem& it = b.items[i];
        if (it.media != Media::Css || it.entry < 0)
            continue;
        EpubText& t = at[b.sheets.n];
        t.at = used;
        st = zr.open(j, b.zip, (uint32_t)it.entry, kCssSheetMax, ReadPart::Css);
        if (st == ReadStatus::Ok)
            st = read_entry(j, zr, sheet + used, (uint32_t)css - used, t.len);
        if (st != ReadStatus::Ok)
            return st;
        used += t.len;
        if (!b.sheets.push(keep, (uint16_t)i))
            return j.no_room();
    }
    CssCount probe;
    for (int pass = 0; pass < 2; pass++) {
        b.css.count_only = pass == 0;
        for (uint32_t k = 0; k < b.sheets.n; k++) {
            st = b.css.add(j, keep, pass ? b.count : probe, (char*)sheet + at[k].at, at[k].len, (uint16_t)k);
            if (st != ReadStatus::Ok)
                return st;
        }
        if (!pass && !b.css.reserve(keep))
            return j.no_room();
    }
    b.css.count_only = false;
    b.css.sheets = b.sheets.n;
    b.css.seal();
    if (!b.row_of.reserve(keep, b.items.n ? b.items.n : 1))
        return j.no_room();
    b.row_of.n = b.items.n;
    for (uint32_t i = 0; i < b.items.n; i++) {
        b.row_of[i] = 0;
        if (b.items[i].entry < 0)
            continue;
        if (!b.rows.push(keep, (uint16_t)i))
            return j.no_room();
        b.row_of[i] = (uint16_t)b.rows.n;
    }
    if (epub_blob_bytes(b) > kOpenBlobMax)
        return j.refuse(ReadPart::Opf, ReadWhy::Model);
    return ReadStatus::Ok;
}

ReadStatus read_open(ReadJob& j, BlobOut& out)
{
    EpubBook& b = g_book;
    b.ready = false;
    j.book->reset();
    ReadStatus st = epub_open(j, b);
    if (st != ReadStatus::Ok)
        return st;
    auto wire = [](Media m) -> uint8_t {
        return (uint8_t)(m == Media::Xhtml ? ReadMedia::Xhtml
                         : m == Media::Svg ? ReadMedia::Svg
                         : m == Media::Jpeg ? ReadMedia::Jpeg
                         : m == Media::Png  ? ReadMedia::Png
                                            : ReadMedia::Other);
    };
    BlobMeta m;
    m.title = BlobStr{b.meta.title.at, b.meta.title.len};
    m.creator = BlobStr{b.meta.creator.at, b.meta.creator.len};
    m.language = BlobStr{b.meta.lang.at, b.meta.lang.len};
    m.ident = BlobStr{b.meta.ident.at, b.meta.ident.len};
    int32_t c = b.meta.cover;
    if (c >= 0 && b.row_of[(uint32_t)c] &&
        (b.items[(uint32_t)c].media == Media::Jpeg || b.items[(uint32_t)c].media == Media::Png))
        m.cover = b.row_of[(uint32_t)c] - 1u;
    m.dir = (uint8_t)b.meta.pdir;
    m.layout = (uint8_t)(b.meta.fixed ? ReadLayout::Paged : ReadLayout::Reflow);
    m.mode = (uint8_t)b.meta.mode;
    m.nav = (uint8_t)b.meta.toc;
    BlobEntry* e = (BlobEntry*)j.work->alloc((size_t)b.rows.n * sizeof(BlobEntry));
    BlobSpine* sp = (BlobSpine*)j.work->alloc((size_t)b.spine.n * sizeof(BlobSpine));
    BlobToc* tc = (BlobToc*)j.work->alloc((size_t)b.toc.n * sizeof(BlobToc));
    if (!e || !sp || !tc)
        return j.no_room();
    for (uint32_t r = 0; r < b.rows.n; r++) {
        const EpubItem& it = b.items[b.rows[r]];
        const ZipEntry& z = b.zip.at((uint32_t)it.entry);
        BlobEntry x;
        x.data = z.data;
        x.csize = z.csize;
        x.usize = z.usize;
        x.method = z.deflated() ? 8 : 0;
        x.media = wire(it.media);
        x.props = (uint8_t)((r == m.cover ? kEntryCover : 0) | ((it.props & kItemNav) ? kEntryNav : 0));
        e[r] = x;
    }
    for (uint32_t i = 0; i < b.spine.n; i++) {
        BlobSpine x;
        x.entry = b.row_of[b.spine[i].item] - 1u;
        x.linear = (b.spine[i].flags & kSpineLinear) ? 1 : 0;
        x.paged = (b.spine[i].flags & kSpineFixed) ? 1 : 0;
        sp[i] = x;
    }
    for (uint32_t i = 0; i < b.toc.n; i++) {
        const EpubToc& t = b.toc[i];
        BlobToc x;
        x.label = BlobStr{t.label, t.len};
        x.frag = t.frag;
        x.spine = t.spine;
        if (t.parent >= 0 && (uint32_t)t.parent < i) {
            x.parent = (uint32_t)t.parent;
            x.depth = t.depth;
        }
        tc[i] = x;
    }
    if (!out.rows(kBlobMeta, &m, 1) || !out.rows(kBlobEntry, e, b.rows.n) || !out.rows(kBlobSpine, sp, b.spine.n) ||
        !out.rows(kBlobToc, tc, b.toc.n) || !out.pool(b.pool.p, b.pool.n))
        return j.refuse(ReadPart::Opf, ReadWhy::Model);
    b.ready = true;
    return ReadStatus::Ok;
}

ReadStatus read_image(ReadJob& j, uint32_t index, BlobOut& out)
{
    EpubBook& b = g_book;
    uint32_t entry = index & 0xFFFF;
    uint64_t from = (uint64_t)(index >> 16) * kImagePart, to = from + kImagePart, at = 0;
    if (!b.ready || entry >= b.rows.n)
        return j.refuse(ReadPart::Size, ReadWhy::Entry);
    const EpubItem& it = b.items[b.rows[entry]];
    const ZipEntry& z = b.zip.at((uint32_t)it.entry);
    if ((it.media != Media::Jpeg && it.media != Media::Png) || !z.deflated() ||
        z.usize > kImageBytesMax || from >= std::max<uint64_t>(z.usize, 1))
        return j.refuse(ReadPart::Size, ReadWhy::Entry);
    ZipRead zr;
    ReadStatus st = zr.open(j, b.zip, (uint32_t)it.entry, z.usize, ReadPart::Size);
    while (st == ReadStatus::Ok && (at < to || to >= z.usize)) {
        const uint8_t* p = nullptr;
        size_t n = 0;
        st = zr.next(j, p, n);
        if (st != ReadStatus::Ok || !n)
            break;
        uint64_t a = std::clamp(from, at, at + n), e = std::clamp(to, at, at + n);
        if (e > a && !out.pool((const char*)p + (a - at), (uint32_t)(e - a)))
            return j.refuse(ReadPart::Size, ReadWhy::Entry);
        at += n;
    }
    return st;
}

void image_size(ReadJob& j, ZipRead& zr, const Zip& z, uint32_t entry, bool png, uint16_t& w, uint16_t& h)
{
    const uint8_t* p = nullptr;
    size_t n = 0;
    uint32_t used = 0;
    auto get = [&]() -> int {
        while (!n)
            if (used >= kImageHeadMax || zr.next(j, p, n) != ReadStatus::Ok || !n)
                return -1;
        n--;
        used++;
        return *p++;
    };
    auto be = [&](int bytes) {
        int64_t v = 0;
        for (int i = 0, c; i < bytes; i++) {
            if ((c = get()) < 0)
                return (int64_t)-1;
            v = v << 8 | c;
        }
        return v;
    };
    auto skip = [&](int64_t bytes) {
        while (bytes > 0 && get() >= 0)
            bytes--;
        return bytes <= 0;
    };
    auto set = [&](int64_t x, int64_t y) {
        if (x < 1 || y < 1 || x > kArtMaxWidth || y > UINT16_MAX)
            return;
        w = (uint16_t)x;
        h = (uint16_t)y;
    };
    w = h = 0;
    if (zr.open(j, z, entry, UINT32_MAX, ReadPart::Size) != ReadStatus::Ok)
        return;
    if (png) {
        if (be(4) != 0x89504E47 || be(4) != 0x0D0A1A0A || be(4) != 13 || be(4) != 0x49484452)
            return;
        int64_t x = be(4);
        set(x, be(4));
        return;
    }
    if (be(2) != 0xFFD8)
        return;
    for (;;) {
        int c = get();
        while (c >= 0 && c != 0xFF)
            c = get();
        while (c == 0xFF)
            c = get();
        if (c <= 0 || c == 0xD9 || c == 0xDA)
            return;
        if (c == 0x01 || (c >= 0xD0 && c <= 0xD8))
            continue;
        int64_t len = be(2);
        if (len < 2)
            return;
        if (c >= 0xC0 && c <= 0xCF && c != 0xC4 && c != 0xC8 && c != 0xCC) {
            if (be(1) < 0)
                return;
            int64_t y = be(2);
            set(be(2), y);
            return;
        }
        if (!skip(len - 2))
            return;
    }
}

}
