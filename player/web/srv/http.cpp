#include "http.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string_view>

#include "../../lib/util.h"
#include "mbedtls/sha1.h"

namespace fd::web {

namespace {

bool tchar(unsigned char c)
{
    return isalnum(c) || (c && strchr("!#$%&'*+-.^_`|~", c));
}

bool same(std::string_view a, const char* b)
{
    size_t n = strlen(b);
    if (a.size() != n)
        return false;
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i]))
            return false;
    return true;
}

void join(std::string& list, const std::string& v)
{
    if (!list.empty())
        list += ',';
    list += v;
}

template <class F>
bool each_item(const std::string& list, F f)
{
    for (size_t at = 0; at <= list.size();) {
        size_t e = list.find(',', at);
        if (e == std::string::npos)
            e = list.size();
        if (f(trim(std::string_view(list).substr(at, e - at))))
            return true;
        at = e + 1;
    }
    return false;
}

bool request_line(std::string_view s, Request& r)
{
    size_t a = 0;
    while (a < s.size() && tchar((unsigned char)s[a]))
        a++;
    if (a == 0 || a > 16 || a >= s.size() || s[a] != ' ')
        return false;
    size_t b = a + 1;
    while (b < s.size() && s[b] > ' ' && s[b] < 0x7f)
        b++;
    if (b == a + 1 || b >= s.size() || s[b] != ' ' || s[a + 1] != '/')
        return false;
    std::string_view v = s.substr(b + 1);
    if (v == "HTTP/1.1")
        r.minor = 1;
    else if (v != "HTTP/1.0")
        return false;
    r.method = std::string(s.substr(0, a));
    r.target = std::string(s.substr(a + 1, b - a - 1));
    return true;
}

bool header_line(std::string_view s, Request& r, bool& host, bool& origin, bool& key, bool& version, bool& range)
{
    size_t c = 0;
    while (c < s.size() && tchar((unsigned char)s[c]))
        c++;
    if (c == 0 || c >= s.size() || s[c] != ':')
        return false;
    for (size_t i = c + 1; i < s.size(); i++) {
        unsigned char ch = (unsigned char)s[i];
        if ((ch < ' ' && ch != '\t') || ch == 0x7f)
            return false;
    }
    std::string_view name = s.substr(0, c);
    std::string v = trim(s.substr(c + 1));
    auto once = [&](bool& seen, std::string& to) {
        if (seen)
            return false;
        seen = true;
        to = v;
        return true;
    };
    if (same(name, "host"))
        return once(host, r.host);
    if (same(name, "origin"))
        return once(origin, r.origin);
    if (same(name, "sec-websocket-key"))
        return once(key, r.key);
    if (same(name, "sec-websocket-version"))
        return once(version, r.version);
    if (same(name, "range"))
        return once(range, r.range);
    if (same(name, "upgrade"))
        join(r.upgrade, v);
    else if (same(name, "connection"))
        join(r.connection, v);
    else if (same(name, "sec-websocket-protocol"))
        join(r.protocol, v);
    else if (same(name, "if-none-match"))
        join(r.match, v);
    else if (same(name, "transfer-encoding") || (same(name, "content-length") && v != "0"))
        r.body = true;
    return true;
}

bool name_ok(const std::string& s)
{
    if (s.empty() || s[0] != '/' || s.size() > 255)
        return false;
    for (unsigned char c : s)
        if (!isalnum(c) && !strchr("-._~/", c))
            return false;
    return true;
}

bool type_ok(const std::string& s)
{
    if (s.empty() || s.size() > 127 || s.find('/') == std::string::npos)
        return false;
    for (unsigned char c : s)
        if (c <= ' ' || c >= 0x7f)
            return false;
    return true;
}

bool path_ok(const std::string& s)
{
    if (s.empty() || s.size() > 255)
        return false;
    for (size_t at = 0; at <= s.size();) {
        size_t e = s.find('/', at);
        if (e == std::string::npos)
            e = s.size();
        std::string_view seg(s.data() + at, e - at);
        if (seg.empty() || seg == "." || seg == "..")
            return false;
        for (unsigned char c : seg)
            if (!isalnum(c) && c != '-' && c != '.' && c != '_')
                return false;
        at = e + 1;
    }
    return true;
}

bool etag_ok(const std::string& s)
{
    if (s.size() != 64)
        return false;
    for (char c : s)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    return true;
}

int b64_value(char c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}

}

Head head_parse(const char* p, size_t n, Request& r, size_t& used)
{
    size_t lim = std::min(n, kHeadMax), end = 0;
    for (size_t i = 3; i < lim && !end; i++)
        if (p[i] == '\n' && p[i - 1] == '\r' && p[i - 2] == '\n' && p[i - 3] == '\r')
            end = i + 1;
    if (!end)
        return n >= kHeadMax ? Head::Big : Head::More;
    used = end;
    r = Request();
    bool first = true, host = false, origin = false, key = false, version = false, range = false;
    for (size_t at = 0;;) {
        size_t e = at;
        while (p[e] != '\r')
            e++;
        if (p[e + 1] != '\n')
            return Head::Bad;
        if (e == at)
            break;
        std::string_view line(p + at, e - at);
        if (first ? !request_line(line, r) : !header_line(line, r, host, origin, key, version, range))
            return Head::Bad;
        first = false;
        at = e + 2;
    }
    return first ? Head::Bad : Head::Done;
}

bool has_token(const std::string& list, const char* token)
{
    return each_item(list, [&](const std::string& t) { return same(t, token); });
}

bool etag_match(const std::string& list, const std::string& etag)
{
    return each_item(list, [&](std::string t) {
        if (t == "*")
            return true;
        if (!t.compare(0, 2, "W/"))
            t.erase(0, 2);
        return t.size() == etag.size() + 2 && t.front() == '"' && t.back() == '"' && !t.compare(1, etag.size(), etag);
    });
}

Range range_parse(const std::string& v, uint64_t size, uint64_t& from, uint64_t& to)
{
    auto num = [](std::string_view s, uint64_t& out) {
        if (s.empty() || s.size() > 19 || s.find_first_not_of("0123456789") != std::string_view::npos)
            return false;
        out = 0;
        for (char c : s)
            out = out * 10 + (uint64_t)(c - '0');
        return true;
    };
    size_t eq = v.find('=');
    if (eq == std::string::npos || !same(trim(std::string_view(v).substr(0, eq)), "bytes"))
        return Range::Whole;
    std::string spec = trim(std::string_view(v).substr(eq + 1));
    size_t dash = spec.find('-');
    if (spec.find(',') != std::string::npos || dash == std::string::npos)
        return Range::Whole;
    std::string_view a = std::string_view(spec).substr(0, dash), b = std::string_view(spec).substr(dash + 1);
    uint64_t x = 0, y = 0;
    if (a.empty()) {
        if (!num(b, y))
            return Range::Whole;
        if (!y || !size)
            return Range::Bad;
        from = y >= size ? 0 : size - y;
        to = size - 1;
        return Range::Part;
    }
    if (!num(a, x) || (!b.empty() && (!num(b, y) || y < x)))
        return Range::Whole;
    if (x >= size)
        return Range::Bad;
    from = x;
    to = b.empty() ? size - 1 : std::min(y, size - 1);
    return Range::Part;
}

bool manifest_parse(const std::string& text, std::vector<File>& out, std::string& why)
{
    out.clear();
    if (text.size() > kManifestMax) {
        why = "over " + std::to_string(kManifestMax) + " bytes";
        return false;
    }
    int line = 0;
    for (size_t at = 0; at < text.size();) {
        size_t e = text.find('\n', at);
        if (e == std::string::npos)
            e = text.size();
        std::string row = text.substr(at, e - at);
        at = e + 1;
        line++;
        auto bad = [&](const char* what) {
            why = "line " + std::to_string(line) + ": " + what;
            out.clear();
            return false;
        };
        std::vector<std::string> f;
        for (size_t a = 0; a <= row.size();) {
            size_t b = row.find(' ', a);
            if (b == std::string::npos)
                b = row.size();
            f.push_back(row.substr(a, b - a));
            a = b + 1;
        }
        if (f.size() != 5)
            return bad("want name, type, size, etag and path");
        File file;
        file.name = f[0];
        file.type = f[1];
        file.etag = f[3];
        file.path = f[4];
        if (!name_ok(file.name))
            return bad("bad name");
        if (!type_ok(file.type))
            return bad("bad type");
        if (f[2].empty() || f[2].size() > 10 || f[2].find_first_not_of("0123456789") != std::string::npos)
            return bad("bad size");
        for (char c : f[2])
            file.size = file.size * 10 + (uint64_t)(c - '0');
        if (file.size > 0xffffffffull)
            return bad("bad size");
        if (!etag_ok(file.etag))
            return bad("bad etag");
        if (!path_ok(file.path))
            return bad("bad path");
        for (const File& o : out)
            if (o.name == file.name)
                return bad("name twice");
        if ((int)out.size() >= kManifestRows)
            return bad("too many rows");
        out.push_back(file);
    }
    return true;
}

std::string base64(const uint8_t* p, size_t n)
{
    static const char k[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string s;
    s.reserve((n + 2) / 3 * 4);
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        s += k[v >> 18 & 63];
        s += k[v >> 12 & 63];
        s += i + 1 < n ? k[v >> 6 & 63] : '=';
        s += i + 2 < n ? k[v & 63] : '=';
    }
    return s;
}

bool ws_key_ok(const std::string& key)
{
    if (key.size() != 24 || key[22] != '=' || key[23] != '=')
        return false;
    for (size_t i = 0; i < 22; i++)
        if (b64_value(key[i]) < 0)
            return false;
    return (b64_value(key[21]) & 15) == 0;
}

std::string ws_accept(const std::string& key)
{
    std::string s = key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    uint8_t h[20];
    if (mbedtls_sha1((const unsigned char*)s.data(), s.size(), h) != 0)
        return "";
    return base64(h, sizeof h);
}

Ws ws_head(const uint8_t* p, size_t n, WsHead& h)
{
    if (n < 2)
        return Ws::More;
    h.fin = p[0] & 0x80;
    h.op = p[0] & 0x0f;
    if ((p[0] & 0x70) || !(p[1] & 0x80) ||
        (h.op != kWsCont && h.op != kWsText && h.op != kWsBinary && h.op != kWsClose && h.op != kWsPing &&
         h.op != kWsPong))
        return Ws::Bad;
    uint8_t l = p[1] & 0x7f;
    h.size = l == 126 ? 4 : l == 127 ? 10 : 2;
    if (n < h.size)
        return Ws::More;
    h.len = l;
    if (l == 126)
        h.len = (uint64_t)p[2] << 8 | p[3];
    if (l == 127) {
        h.len = 0;
        for (int i = 2; i < 10; i++)
            h.len = h.len << 8 | p[i];
        if (h.len >> 63)
            return Ws::Bad;
    }
    if (h.op >= kWsClose && (!h.fin || h.len > 125))
        return Ws::Bad;
    if (n < h.size + 4)
        return Ws::More;
    memcpy(h.mask, p + h.size, 4);
    h.size += 4;
    return Ws::Ok;
}

size_t ws_frame(uint8_t* out, uint8_t op, size_t len)
{
    out[0] = 0x80 | op;
    if (len <= 125) {
        out[1] = (uint8_t)len;
        return 2;
    }
    if (len <= 0xffff) {
        out[1] = 126;
        out[2] = (uint8_t)(len >> 8);
        out[3] = (uint8_t)len;
        return 4;
    }
    out[1] = 127;
    for (int i = 0; i < 8; i++)
        out[2 + i] = (uint8_t)((uint64_t)len >> (56 - 8 * i));
    return 10;
}

size_t WsReader::feed(const uint8_t* p, size_t n, size_t room, WsIn& in)
{
    size_t used = 0;
    while (!in.fail && !in.closed) {
        if (frame_) {
            if (!left_) {
                frame_ = false;
                continue;
            }
            size_t k = (size_t)std::min<uint64_t>(left_, std::min(n - used, room - std::min(room, in.data.size())));
            if (!k)
                break;
            size_t o = in.data.size();
            in.data.append((const char*)p + used, k);
            for (size_t i = 0; i < k; i++)
                in.data[o + i] ^= (char)mask_[(at_ + i) & 3];
            at_ += k;
            left_ -= k;
            used += k;
            continue;
        }
        WsHead h;
        Ws r = ws_head(p + used, n - used, h);
        if (r == Ws::More)
            break;
        if (r == Ws::Bad) {
            in.fail = 1002;
            break;
        }
        if (h.op >= kWsClose) {
            if (n - used < h.size + h.len)
                break;
            std::string pl((const char*)p + used + h.size, (size_t)h.len);
            for (size_t i = 0; i < pl.size(); i++)
                pl[i] ^= (char)h.mask[i & 3];
            used += h.size + (size_t)h.len;
            if (h.op == kWsClose && h.len == 1)
                in.fail = 1002;
            else if (h.op == kWsClose)
                in.closed = true;
            else if (h.op == kWsPing)
                in.pings.push_back(pl);
            continue;
        }
        if (!message_)
            size_ = 0;
        if (message_ != (h.op == kWsCont)) {
            in.fail = 1002;
            break;
        }
        if (h.op == kWsText) {
            in.fail = 1003;
            break;
        }
        if (h.len > kMsgMax - size_) {
            in.fail = 1009;
            break;
        }
        used += h.size;
        size_ += h.len;
        message_ = !h.fin;
        frame_ = true;
        left_ = h.len;
        at_ = 0;
        memcpy(mask_, h.mask, 4);
    }
    return used;
}

}
