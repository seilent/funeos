#include "url.h"

#include <vector>

namespace fd {

namespace {

bool host_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.';
}

bool target_ok(const std::string& t)
{
    if (t.empty() || t[0] != '/')
        return false;
    for (unsigned char c : t)
        if (c <= 0x20 || c >= 0x7f)
            return false;
    return true;
}

std::string remove_dots(const std::string& path)
{
    std::vector<std::string> out;
    bool trail = false;
    size_t at = 1;
    for (;;) {
        size_t e = path.find('/', at);
        bool last = e == std::string::npos;
        std::string seg = path.substr(at, last ? std::string::npos : e - at);
        trail = false;
        if (seg == "..") {
            if (!out.empty())
                out.pop_back();
            trail = true;
        } else if (seg == ".") {
            trail = true;
        } else if (!last) {
            out.push_back(seg);
        } else if (seg.empty()) {
            trail = true;
        } else {
            out.push_back(seg);
        }
        if (last)
            break;
        at = e + 1;
    }
    std::string r;
    for (const std::string& seg : out)
        r += "/" + seg;
    if (trail || r.empty())
        r += "/";
    return r;
}

}

std::string Url::authority() const
{
    int def = tls() ? 443 : 80;
    return port == def ? host : host + ":" + std::to_string(port);
}

std::string Url::text() const { return scheme + "://" + authority() + target; }

bool ipv4_parse(const std::string& s, uint32_t& addr)
{
    uint32_t v = 0;
    int parts = 0;
    size_t i = 0;
    while (parts < 4) {
        if (i >= s.size() || s[i] < '0' || s[i] > '9')
            return false;
        uint32_t x = 0;
        size_t b = i;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9' && i - b < 3)
            x = x * 10 + (uint32_t)(s[i++] - '0');
        if (x > 255 || (i - b > 1 && s[b] == '0'))
            return false;
        v = v << 8 | x;
        parts++;
        if (parts < 4) {
            if (i >= s.size() || s[i] != '.')
                return false;
            i++;
        }
    }
    if (i != s.size())
        return false;
    addr = v;
    return true;
}

std::string ipv4_text(uint32_t a)
{
    return std::to_string(a >> 24) + "." + std::to_string(a >> 16 & 255) + "." + std::to_string(a >> 8 & 255) + "." +
           std::to_string(a & 255);
}

bool url_parse(const std::string& s, Url& u)
{
    size_t c = s.find("://");
    if (c == std::string::npos)
        return false;
    Url r;
    for (size_t i = 0; i < c; i++)
        r.scheme += (char)(s[i] >= 'A' && s[i] <= 'Z' ? s[i] + 32 : s[i]);
    if (r.scheme != "https" && r.scheme != "http")
        return false;
    size_t a = c + 3;
    size_t e = s.find_first_of("/?#", a);
    if (e == std::string::npos)
        e = s.size();
    std::string auth = s.substr(a, e - a);
    if (auth.find('@') != std::string::npos || auth.empty() || auth[0] == '[')
        return false;
    size_t colon = auth.rfind(':');
    r.port = r.tls() ? 443 : 80;
    if (colon != std::string::npos) {
        std::string p = auth.substr(colon + 1);
        auth.resize(colon);
        if (p.empty() || p.size() > 5)
            return false;
        int v = 0;
        for (char ch : p) {
            if (ch < '0' || ch > '9')
                return false;
            v = v * 10 + (ch - '0');
        }
        if (v < 1 || v > 65535)
            return false;
        r.port = v;
    }
    for (char ch : auth) {
        char l = ch >= 'A' && ch <= 'Z' ? (char)(ch + 32) : ch;
        if (!host_char(l))
            return false;
        r.host += l;
    }
    if (r.host.empty() || r.host.front() == '.' || r.host.front() == '-')
        return false;
    std::string rest = s.substr(e);
    size_t h = rest.find('#');
    if (h != std::string::npos)
        rest.resize(h);
    if (rest.empty() || rest[0] == '?')
        rest = "/" + rest;
    size_t q = rest.find('?');
    std::string path = q == std::string::npos ? rest : rest.substr(0, q);
    std::string query = q == std::string::npos ? "" : rest.substr(q);
    r.target = remove_dots(path) + query;
    if (!target_ok(r.target))
        return false;
    u = r;
    return true;
}

bool url_resolve(const Url& base, const std::string& ref, Url& out)
{
    if (ref.find("://") != std::string::npos && ref.find("://") < ref.find_first_of("/?#"))
        return url_parse(ref, out);
    if (ref.compare(0, 2, "//") == 0)
        return url_parse(base.scheme + ":" + ref, out);
    if (ref.empty())
        return url_parse(base.text(), out);
    std::string t;
    if (ref[0] == '/') {
        t = ref;
    } else if (ref[0] == '?') {
        size_t q = base.target.find('?');
        t = (q == std::string::npos ? base.target : base.target.substr(0, q)) + ref;
    } else {
        size_t q = base.target.find('?');
        std::string p = q == std::string::npos ? base.target : base.target.substr(0, q);
        t = p.substr(0, p.rfind('/') + 1) + ref;
    }
    return url_parse(base.scheme + "://" + base.authority() + t, out);
}

bool url_in(const Url& u, const std::vector<std::string>& hosts)
{
    if (!u.tls() || u.port != 443)
        return false;
    for (const std::string& h : hosts)
        if (u.host == h || (h.size() > 1 && h[0] == '.' && u.host.size() > h.size() &&
                            u.host.compare(u.host.size() - h.size(), h.size(), h) == 0))
            return true;
    return false;
}

}
