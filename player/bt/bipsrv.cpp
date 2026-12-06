#include "bipsrv.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <strings.h>

namespace fd {

namespace {

const uint32_t kConnId = 1;
const char kThumbType[] = "x-bt/img-thm";
const char kImageType[] = "x-bt/img-img";
const char kPropsType[] = "x-bt/img-properties";

std::vector<uint8_t> reply(uint8_t code) { return obex_done({code, 0, 0}); }

std::string text(const ObexHeader& h)
{
    const char* p = (const char*)h.data;
    return std::string(p, strnlen(p, h.size));
}

std::string unicode(const ObexHeader& h)
{
    std::string s;
    for (size_t i = 0; i + 1 < h.size; i += 2) {
        uint16_t c = uint16_t(h.data[i] << 8 | h.data[i + 1]);
        if (!c)
            break;
        if (c > 0x7F)
            return "";
        s.push_back(char(c));
    }
    return s;
}

bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

std::string image_element(const std::string& x)
{
    for (size_t i = x.find("<image"); i != std::string::npos; i = x.find("<image", i + 1)) {
        size_t from = i + 6;
        if (from < x.size() && space(x[from])) {
            size_t to = from;
            for (char q = 0; to < x.size() && (q || x[to] != '>'); to++)
                if (q ? x[to] == q : x[to] == '"' || x[to] == '\'')
                    q = q ? 0 : x[to];
            return x.substr(from, to - from);
        }
    }
    return "";
}

std::string attr(const std::string& e, const char* name)
{
    size_t n = strlen(name);
    for (size_t i = e.find(name); i != std::string::npos; i = e.find(name, i + 1)) {
        if (i && !space(e[i - 1]))
            continue;
        size_t j = i + n;
        while (j < e.size() && space(e[j]))
            j++;
        if (j >= e.size() || e[j] != '=')
            continue;
        j++;
        while (j < e.size() && space(e[j]))
            j++;
        if (j >= e.size() || (e[j] != '"' && e[j] != '\''))
            return "";
        size_t to = e.find(e[j], j + 1);
        return to == std::string::npos ? "" : e.substr(j + 1, to - j - 1);
    }
    return "";
}

bool number(const char*& p, int& out)
{
    if (!isdigit((unsigned char)*p))
        return false;
    char* end = nullptr;
    errno = 0;
    long v = strtol(p, &end, 10);
    if (end == p || errno || v < 0 || v > 65535)
        return false;
    out = int(v);
    p = end;
    return true;
}

bool acceptable(const std::string& desc, int side)
{
    std::string e = image_element(desc), enc = attr(e, "encoding"), px = attr(e, "pixel");
    if (!enc.empty() && strcasecmp(enc.c_str(), "JPEG"))
        return false;
    if (px.empty())
        return true;
    const char* p = px.c_str();
    int w1 = 0, h1 = 0, w2 = 0, h2 = 0;
    if (!number(p, w1) || *p != '*')
        return false;
    bool aspect = *++p == '*';
    if (aspect)
        p++;
    else if (!number(p, h1))
        return false;
    if (!*p)
        return !aspect && w1 == side && h1 == side;
    if (*p != '-' || !number(++p, w2) || *p != '*' || !number(++p, h2) || *p)
        return false;
    return aspect ? w2 == h2 && w1 <= side && side <= w2 : w1 <= side && side <= w2 && h1 <= side && side <= h2;
}

std::vector<uint8_t> properties(const std::string& handle, const BipImage& img)
{
    std::string px = std::to_string(img.side) + "*" + std::to_string(img.side);
    std::string x = "<image-properties version=\"1.0\" handle=\"" + handle + "\">\n<native encoding=\"JPEG\" pixel=\"" +
                    px + "\" size=\"" + std::to_string(img.jpg->size()) + "\"/>\n</image-properties>\n";
    return std::vector<uint8_t>(x.begin(), x.end());
}

}

std::vector<uint8_t> BipServer::answer(const uint8_t* p, size_t n, const Find& find)
{
    uint8_t op = n ? p[0] : 0;
    ObexPacket r;
    if (!obex_parse(p, n, op == kObexConnect, r))
        return reply(kObexBadRequest);
    if (op == kObexConnect)
        return connect(r);
    if (op == kObexDisconnect) {
        closed_ = true;
        return reply(kObexOk);
    }
    if (op == kObexAbort) {
        body_.reset();
        type_.clear();
        handle_.clear();
        desc_.clear();
        return reply(kObexOk);
    }
    if ((op & 0x7F) == (kObexGet & 0x7F))
        return connected_ ? get(r, op & 0x80, find) : reply(kObexForbidden);
    return reply(kObexNotImplemented);
}

std::vector<uint8_t> BipServer::connect(const ObexPacket& r)
{
    const ObexHeader* t = r.find(kObexTarget);
    bool target = t && t->size == sizeof kBipTarget && !memcmp(t->data, kBipTarget, sizeof kBipTarget);
    uint8_t code = !target ? kObexForbidden : r.max_packet < 255 ? kObexBadRequest : kObexOk;
    std::vector<uint8_t> v = {code, 0, 0, 0x10, 0x00};
    obex_put16(v, max_);
    if (code == kObexOk) {
        connected_ = true;
        peer_max_ = r.max_packet;
        body_.reset();
        v.push_back(kObexConnectionId);
        obex_put32(v, kConnId);
        v.push_back(kObexWho);
        obex_put16(v, uint16_t(3 + sizeof kBipTarget));
        v.insert(v.end(), kBipTarget, kBipTarget + sizeof kBipTarget);
    }
    return obex_done(v);
}

std::vector<uint8_t> BipServer::get(const ObexPacket& r, bool final, const Find& find)
{
    if (body_)
        return body();
    for (const ObexHeader& h : r.headers) {
        if (h.id == kObexType)
            type_ = text(h);
        else if (h.id == kObexImgHandle)
            handle_ = unicode(h);
        else if (h.id == kObexImgDescription)
            desc_.assign((const char*)h.data, h.size);
    }
    if (!final)
        return reply(kObexContinue);
    std::string type, handle, desc;
    type.swap(type_);
    handle.swap(handle_);
    desc.swap(desc_);
    bool thumb = type == kThumbType, image = type == kImageType, props = type == kPropsType;
    if (!thumb && !image && !props)
        return reply(kObexBadRequest);
    BipImage img = bip_handle_ok(handle) ? find(handle) : BipImage();
    if (!img.jpg || img.jpg->empty())
        return reply(kObexNotFound);
    if (image && !desc.empty() && !acceptable(desc, img.side))
        return reply(kObexNotAcceptable);
    body_ = props ? std::make_shared<const std::vector<uint8_t>>(properties(handle, img)) : img.jpg;
    sent_ = 0;
    return body();
}

std::vector<uint8_t> BipServer::body()
{
    size_t total = body_->size(), size = std::min<size_t>(cap_, peer_max_);
    std::vector<uint8_t> v = {kObexContinue, 0, 0};
    if (!sent_) {
        v.push_back(kObexLength);
        obex_put32(v, uint32_t(total));
    }
    size_t n = std::min(size - v.size() - 3, total - sent_);
    bool end = sent_ + n == total;
    v[0] = end ? kObexOk : kObexContinue;
    v.push_back(end ? kObexEndOfBody : kObexBody);
    obex_put16(v, uint16_t(3 + n));
    v.insert(v.end(), body_->begin() + (long)sent_, body_->begin() + (long)(sent_ + n));
    sent_ += n;
    if (end)
        body_.reset();
    return obex_done(v);
}

}
