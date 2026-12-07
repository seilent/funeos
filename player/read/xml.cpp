#include "xml.h"

#include <cstring>

namespace fd {

namespace {

constexpr uint32_t kTextPiece = 4096;
constexpr uint32_t kTextSlack = 32;

bool name_start(uint8_t c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == ':' || c >= 0x80;
}

bool name_char(uint8_t c) { return name_start(c) || (c >= '0' && c <= '9') || c == '-' || c == '.'; }

bool xml_space(uint8_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

bool lead_of(std::string_view part, std::string_view whole, bool fold)
{
    if (part.size() > whole.size())
        return false;
    return fold ? ascii_ieq(part, whole.substr(0, part.size())) : part == whole.substr(0, part.size());
}

struct XmlNamed {
    const char* n;
    uint32_t c;
};

constexpr XmlNamed kNamed[] = {
    {"lt", '<'},        {"gt", '>'},        {"amp", '&'},       {"quot", '"'},      {"apos", '\''},
    {"nbsp", 0xA0},     {"ensp", 0x2002},   {"emsp", 0x2003},   {"thinsp", 0x2009}, {"zwnj", 0x200C},
    {"zwj", 0x200D},    {"lrm", 0x200E},    {"rlm", 0x200F},    {"copy", 0xA9},     {"reg", 0xAE},
    {"hellip", 0x2026}, {"mdash", 0x2014},  {"ndash", 0x2013},  {"lsquo", 0x2018},  {"rsquo", 0x2019},
    {"ldquo", 0x201C},  {"rdquo", 0x201D},  {"middot", 0xB7},   {"times", 0xD7}};

}

bool Xml::init(Arena& a)
{
    arena_ = &a;
    stack_ = (char*)a.alloc((size_t)kXmlDepth * kXmlName);
    anames_ = (char*)a.alloc((size_t)kXmlAttrs * kXmlName);
    text_ = (char*)a.alloc(kTextPiece + kTextSlack);
    vals_ = ReadVec<char>{};
    begin();
    return stack_ && anames_ && text_;
}

void Xml::begin()
{
    in_ = nullptr;
    in_n_ = in_i_ = 0;
    base_ = at_ = tag_at_ = text_at_ = 0;
    last_ = flush_ = started_ = seen_ = cr_ = false;
    s_ = S::Bom0;
    ref_back_ = S::Text;
    why_ = ReadWhy::None;
    name_n_ = 0;
    depth_ = 0;
    na_ = 0;
    vals_.n = 0;
    quote_ = 0;
    text_n_ = 0;
    u_ = Utf8Step{};
    ref_n_ = 0;
    bang_n_ = 0;
    tail_[0] = tail_[1] = 0;
    cdata_close_ = 0;
    pi_n_ = 0;
    pi_over_ = false;
}

void Xml::feed(const uint8_t* p, size_t n)
{
    base_ += in_n_;
    in_ = p;
    in_n_ = n;
    in_i_ = 0;
}

std::string_view Xml::local() const
{
    std::string_view n = name();
    size_t k = n.rfind(':');
    return k == std::string_view::npos ? n : n.substr(k + 1);
}

std::string_view Xml::attr_name(uint32_t i) const
{
    return i < na_ ? std::string_view(anames_ + (size_t)i * kXmlName, an_n_[i]) : std::string_view();
}

std::string_view Xml::attr_value(uint32_t i) const
{
    return i < na_ && av_n_[i] ? std::string_view(vals_.p + av_off_[i], av_n_[i]) : std::string_view();
}

bool Xml::attr(std::string_view qname, std::string_view& v) const
{
    for (uint32_t i = 0; i < na_; i++)
        if (attr_name(i) == qname) {
            v = attr_value(i);
            return true;
        }
    v = std::string_view();
    return false;
}

bool Xml::attr_local(std::string_view lname, std::string_view& v) const
{
    for (uint32_t i = 0; i < na_; i++) {
        std::string_view n = attr_name(i);
        size_t k = n.rfind(':');
        if ((k == std::string_view::npos ? n : n.substr(k + 1)) == lname) {
            v = attr_value(i);
            return true;
        }
    }
    v = std::string_view();
    return false;
}

XmlTok Xml::bad(ReadWhy w)
{
    why_ = w == ReadWhy::None ? ReadWhy::Syntax : w;
    return XmlTok::Bad;
}

bool Xml::text_cp(uint32_t c)
{
    if (text_n_ + 4 > kTextPiece + kTextSlack)
        return false;
    text_n_ += utf8_emit(c, text_ + text_n_);
    return true;
}

bool Xml::text_byte(uint8_t b)
{
    if (b < 0x80 && !u_.need) {
        text_[text_n_++] = (char)b;
        return true;
    }
    uint32_t cps[2];
    int k = u_.put(b, cps);
    for (int i = 0; i < k; i++)
        text_cp(cps[i]);
    return true;
}

bool Xml::value_cp(uint32_t c)
{
    char u[4];
    uint32_t k = utf8_emit(c, u);
    if (vals_.n - av_off_[na_] + k > kXmlValue) {
        why_ = ReadWhy::Value;
        return false;
    }
    if (!vals_.append(*arena_, u, k)) {
        why_ = ReadWhy::Arena;
        return false;
    }
    return true;
}

bool Xml::value_byte(uint8_t b)
{
    uint32_t cps[2];
    int k = u_.put(b, cps);
    for (int i = 0; i < k; i++)
        if (!value_cp(cps[i]))
            return false;
    return true;
}

bool Xml::ref_end()
{
    uint32_t c = kBadCode;
    std::string_view r(ref_, ref_n_);
    if (!r.empty() && r[0] == '#') {
        bool hex = r.size() > 1 && (r[1] == 'x' || r[1] == 'X');
        std::string_view d = r.substr(hex ? 2 : 1);
        uint32_t v = 0;
        bool ok = !d.empty();
        for (char ch : d) {
            uint32_t k;
            if (ch >= '0' && ch <= '9')
                k = (uint32_t)(ch - '0');
            else if (hex && ch >= 'a' && ch <= 'f')
                k = (uint32_t)(ch - 'a' + 10);
            else if (hex && ch >= 'A' && ch <= 'F')
                k = (uint32_t)(ch - 'A' + 10);
            else {
                ok = false;
                break;
            }
            v = v * (hex ? 16u : 10u) + k;
        }
        if (ok && v && v <= 0x10FFFF && !(v >= 0xD800 && v <= 0xDFFF))
            c = v;
    } else {
        for (const XmlNamed& e : kNamed)
            if (r == e.n) {
                c = e.c;
                break;
            }
    }
    return ref_back_ == S::Text ? text_cp(c) : value_cp(c);
}

bool Xml::ref_raw()
{
    bool text = ref_back_ == S::Text;
    if (!(text ? text_cp('&') : value_cp('&')))
        return false;
    for (uint32_t i = 0; i < ref_n_; i++)
        if (!(text ? text_cp((uint8_t)ref_[i]) : value_cp((uint8_t)ref_[i])))
            return false;
    return true;
}

bool Xml::name_ok(const char* s, uint32_t n) const { return n > 0 && utf8_strict(s, n); }

bool Xml::pi_end()
{
    bool first = !started_;
    started_ = true;
    if (!first)
        return true;
    std::string_view p(pi_, pi_n_);
    if (p.substr(0, 3) != "xml" || (p.size() > 3 && !xml_space((uint8_t)p[3]) && p[3] != '?'))
        return true;
    if (pi_over_)
        return false;
    size_t k = p.find("encoding");
    if (k == std::string_view::npos)
        return true;
    k += 8;
    while (k < p.size() && xml_space((uint8_t)p[k]))
        k++;
    if (k >= p.size() || p[k] != '=')
        return false;
    k++;
    while (k < p.size() && xml_space((uint8_t)p[k]))
        k++;
    if (k >= p.size() || (p[k] != '"' && p[k] != '\''))
        return false;
    char q = p[k++];
    size_t e = p.find(q, k);
    if (e == std::string_view::npos)
        return false;
    return ascii_ieq(p.substr(k, e - k), "utf-8") || ascii_ieq(p.substr(k, e - k), "utf8");
}

XmlTok Xml::emit_text()
{
    at_ = text_at_;
    flush_ = true;
    return XmlTok::Text;
}

XmlTok Xml::emit_start(bool empty)
{
    if (depth_ + 1 > kXmlDepth)
        return bad(ReadWhy::Depth);
    at_ = tag_at_;
    started_ = true;
    seen_ = true;
    if (!empty) {
        memcpy(stack_ + (size_t)depth_ * kXmlName, name_, name_n_);
        stack_n_[depth_] = (uint8_t)name_n_;
        depth_++;
    }
    return empty ? XmlTok::Empty : XmlTok::Start;
}

XmlTok Xml::emit_end()
{
    if (!depth_)
        return bad(ReadWhy::Mismatch);
    uint32_t k = depth_ - 1;
    if (stack_n_[k] != name_n_ || memcmp(stack_ + (size_t)k * kXmlName, name_, name_n_) != 0)
        return bad(ReadWhy::Mismatch);
    depth_ = k;
    na_ = 0;
    at_ = tag_at_;
    started_ = true;
    return XmlTok::End;
}

XmlTok Xml::next()
{
    if (why_ != ReadWhy::None)
        return XmlTok::Bad;
    if (flush_) {
        flush_ = false;
        text_n_ = 0;
    }
    while (in_i_ < in_n_) {
        uint8_t b = in_[in_i_];
        uint64_t here = base_ + in_i_;
        if (b == '\n' && cr_) {
            cr_ = false;
            in_i_++;
            continue;
        }
        cr_ = b == '\r';
        switch (s_) {
        case S::Bom0:
            if (b == 0xEF) {
                s_ = S::Bom1;
                in_i_++;
                continue;
            }
            if (b == 0xFE || b == 0xFF || b == 0)
                return bad(ReadWhy::Encoding);
            s_ = S::Text;
            continue;
        case S::Bom1:
            if (b != 0xBB)
                return bad(ReadWhy::Encoding);
            s_ = S::Bom2;
            in_i_++;
            continue;
        case S::Bom2:
            if (b != 0xBF)
                return bad(ReadWhy::Encoding);
            s_ = S::Text;
            in_i_++;
            continue;
        case S::Text: {
            if (text_n_ >= kTextPiece)
                return emit_text();
            if (b == '<' || b == '&') {
                uint32_t c;
                if (u_.flush(&c))
                    text_cp(c);
                in_i_++;
                if (b == '&') {
                    if (!text_n_)
                        text_at_ = here;
                    started_ = true;
                    ref_n_ = 0;
                    ref_back_ = S::Text;
                    s_ = S::Ref;
                    continue;
                }
                tag_at_ = here;
                s_ = S::Open;
                if (text_n_)
                    return emit_text();
                continue;
            }
            if (!text_n_ && !u_.need)
                text_at_ = here;
            if (!xml_space(b))
                started_ = true;
            in_i_++;
            text_byte(b == '\r' ? '\n' : b);
            if (text_n_ >= kTextPiece)
                return emit_text();
            continue;
        }
        case S::Ref: {
            bool refc = (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || (b >= '0' && b <= '9') || b == '#';
            if (b == ';') {
                in_i_++;
                s_ = ref_back_;
                if (!ref_end())
                    return bad(why_);
                if (s_ == S::Text && text_n_ >= kTextPiece)
                    return emit_text();
                continue;
            }
            if (refc && ref_n_ < sizeof ref_) {
                ref_[ref_n_++] = (char)b;
                in_i_++;
                if (ref_[0] == '#') {
                    uint32_t lead = ref_n_ > 1 && (ref_[1] == 'x' || ref_[1] == 'X') ? 2 : 1;
                    if (ref_n_ > lead + kXmlRefDigits)
                        return bad(ReadWhy::Ref);
                }
                continue;
            }
            s_ = ref_back_;
            if (!ref_raw())
                return bad(why_);
            if (s_ == S::Text && text_n_ >= kTextPiece)
                return emit_text();
            continue;
        }
        case S::Open:
            if (b == '/') {
                in_i_++;
                name_n_ = 0;
                s_ = S::EName;
                continue;
            }
            if (b == '!') {
                in_i_++;
                bang_n_ = 0;
                s_ = S::Bang;
                continue;
            }
            if (b == '?') {
                in_i_++;
                pi_n_ = 0;
                pi_over_ = false;
                tail_[0] = tail_[1] = 0;
                s_ = S::Pi;
                continue;
            }
            if (name_start(b)) {
                name_n_ = 0;
                na_ = 0;
                vals_.n = 0;
                s_ = S::SName;
                continue;
            }
            return bad(ReadWhy::Syntax);
        case S::SName:
            if (name_char(b)) {
                if (name_n_ == kXmlName)
                    return bad(ReadWhy::Name);
                name_[name_n_++] = (char)b;
                in_i_++;
                continue;
            }
            if (!name_ok(name_, name_n_))
                return bad(ReadWhy::Name);
            if (xml_space(b)) {
                in_i_++;
                s_ = S::InTag;
                continue;
            }
            if (b == '/') {
                in_i_++;
                s_ = S::Slash;
                continue;
            }
            if (b == '>') {
                in_i_++;
                s_ = S::Text;
                return emit_start(false);
            }
            return bad(ReadWhy::Syntax);
        case S::InTag:
            if (xml_space(b)) {
                in_i_++;
                continue;
            }
            if (b == '/') {
                in_i_++;
                s_ = S::Slash;
                continue;
            }
            if (b == '>') {
                in_i_++;
                s_ = S::Text;
                return emit_start(false);
            }
            if (name_start(b)) {
                if (na_ == kXmlAttrs)
                    return bad(ReadWhy::Attrs);
                an_n_[na_] = 0;
                s_ = S::AName;
                continue;
            }
            return bad(ReadWhy::Syntax);
        case S::AName:
            if (name_char(b)) {
                if (an_n_[na_] == kXmlName)
                    return bad(ReadWhy::Name);
                anames_[(size_t)na_ * kXmlName + an_n_[na_]++] = (char)b;
                in_i_++;
                continue;
            }
            if (!name_ok(anames_ + (size_t)na_ * kXmlName, an_n_[na_]))
                return bad(ReadWhy::Name);
            if (xml_space(b)) {
                in_i_++;
                s_ = S::AEq;
                continue;
            }
            if (b == '=') {
                in_i_++;
                s_ = S::AQ;
                continue;
            }
            return bad(ReadWhy::Syntax);
        case S::AEq:
            if (xml_space(b)) {
                in_i_++;
                continue;
            }
            if (b == '=') {
                in_i_++;
                s_ = S::AQ;
                continue;
            }
            return bad(ReadWhy::Syntax);
        case S::AQ:
            if (xml_space(b)) {
                in_i_++;
                continue;
            }
            if (b == '"' || b == '\'') {
                in_i_++;
                quote_ = b;
                av_off_[na_] = vals_.n;
                av_n_[na_] = 0;
                s_ = S::AVal;
                continue;
            }
            return bad(ReadWhy::Syntax);
        case S::AVal: {
            if (b == quote_ || b == '&') {
                uint32_t c;
                in_i_++;
                if (u_.flush(&c) && !value_cp(c))
                    return bad(why_);
                if (b == '&') {
                    ref_n_ = 0;
                    ref_back_ = S::AVal;
                    s_ = S::Ref;
                    continue;
                }
                av_n_[na_] = vals_.n - av_off_[na_];
                for (uint32_t i = 0; i < na_; i++)
                    if (an_n_[i] == an_n_[na_] &&
                        memcmp(anames_ + (size_t)i * kXmlName, anames_ + (size_t)na_ * kXmlName, an_n_[i]) == 0)
                        return bad(ReadWhy::Twice);
                na_++;
                s_ = S::AAfter;
                continue;
            }
            if (b == '<')
                return bad(ReadWhy::Syntax);
            in_i_++;
            if (!value_byte(xml_space(b) ? ' ' : b))
                return bad(why_);
            continue;
        }
        case S::AAfter:
            if (xml_space(b)) {
                in_i_++;
                s_ = S::InTag;
                continue;
            }
            if (b == '/') {
                in_i_++;
                s_ = S::Slash;
                continue;
            }
            if (b == '>') {
                in_i_++;
                s_ = S::Text;
                return emit_start(false);
            }
            return bad(ReadWhy::Syntax);
        case S::Slash:
            if (b == '>') {
                in_i_++;
                s_ = S::Text;
                return emit_start(true);
            }
            return bad(ReadWhy::Syntax);
        case S::EName:
            if (name_char(b) && (name_n_ || name_start(b))) {
                if (name_n_ == kXmlName)
                    return bad(ReadWhy::Name);
                name_[name_n_++] = (char)b;
                in_i_++;
                continue;
            }
            if (!name_ok(name_, name_n_))
                return bad(ReadWhy::Syntax);
            if (xml_space(b)) {
                in_i_++;
                s_ = S::EWs;
                continue;
            }
            if (b == '>') {
                in_i_++;
                s_ = S::Text;
                return emit_end();
            }
            return bad(ReadWhy::Syntax);
        case S::EWs:
            if (xml_space(b)) {
                in_i_++;
                continue;
            }
            if (b == '>') {
                in_i_++;
                s_ = S::Text;
                return emit_end();
            }
            return bad(ReadWhy::Syntax);
        case S::Bang: {
            in_i_++;
            bang_[bang_n_++] = (char)b;
            std::string_view g(bang_, bang_n_);
            if (g == "--") {
                tail_[0] = tail_[1] = 0;
                s_ = S::Comment;
                continue;
            }
            if (g == "[CDATA[") {
                cdata_close_ = 0;
                s_ = S::CData;
                continue;
            }
            if (g.size() == 7 && ascii_ieq(g, "DOCTYPE")) {
                quote_ = 0;
                s_ = S::Doctype;
                continue;
            }
            if (!lead_of(g, "--", false) && !lead_of(g, "[CDATA[", false) && !lead_of(g, "DOCTYPE", true))
                return bad(ReadWhy::Syntax);
            continue;
        }
        case S::Comment:
            in_i_++;
            if (b == '>' && tail_[0] == '-' && tail_[1] == '-') {
                s_ = S::Text;
                continue;
            }
            tail_[0] = tail_[1];
            tail_[1] = b;
            continue;
        case S::CData:
            if (text_n_ >= kTextPiece)
                return emit_text();
            in_i_++;
            if (b == '>' && cdata_close_ == 2) {
                cdata_close_ = 0;
                s_ = S::Text;
                continue;
            }
            if (!text_n_ && !u_.need)
                text_at_ = here;
            started_ = true;
            if (b == ']' && cdata_close_ < 2) {
                cdata_close_++;
                continue;
            }
            if (b == ']') {
                text_byte(']');
            } else {
                for (; cdata_close_; cdata_close_--)
                    text_byte(']');
                text_byte(b == '\r' ? '\n' : b);
            }
            if (text_n_ >= kTextPiece)
                return emit_text();
            continue;
        case S::Pi:
            in_i_++;
            if (b == '>' && tail_[1] == '?') {
                if (!pi_end())
                    return bad(ReadWhy::Encoding);
                s_ = S::Text;
                continue;
            }
            tail_[1] = b;
            if (!started_) {
                if (pi_n_ < sizeof pi_)
                    pi_[pi_n_++] = (char)b;
                else
                    pi_over_ = true;
            }
            continue;
        case S::Doctype:
            in_i_++;
            if (quote_) {
                if (b == quote_)
                    quote_ = 0;
                continue;
            }
            if (b == '"' || b == '\'') {
                quote_ = b;
                continue;
            }
            if (b == '[')
                return bad(ReadWhy::Doctype);
            if (b == '>')
                s_ = S::Text;
            continue;
        }
    }
    if (!last_)
        return XmlTok::More;
    if (s_ == S::Ref && ref_back_ == S::Text) {
        s_ = S::Text;
        ref_raw();
    }
    if (s_ == S::Text) {
        uint32_t c;
        if (u_.flush(&c))
            text_cp(c);
        if (text_n_)
            return emit_text();
    }
    if ((s_ != S::Text && s_ != S::Bom0) || depth_)
        return bad(ReadWhy::Unclosed);
    if (!seen_)
        return bad(ReadWhy::Syntax);
    return XmlTok::Done;
}

}
