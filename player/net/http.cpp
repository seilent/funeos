#include "http.h"

#include <algorithm>
#include <cstring>

namespace fd {

namespace {

char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

std::string trim_ows(const std::string& s)
{
    size_t b = s.find_first_not_of(" \t");
    if (b == std::string::npos)
        return "";
    size_t e = s.find_last_not_of(" \t");
    return s.substr(b, e - b + 1);
}

bool token_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("!#$%&'*+-.^_`|~", c);
}

bool digits(const std::string& s, int64_t& v)
{
    if (s.empty() || s.size() > 18)
        return false;
    v = 0;
    for (char c : s) {
        if (c < '0' || c > '9')
            return false;
        v = v * 10 + (c - '0');
    }
    return true;
}

bool has_token(const std::string& v, const char* tok)
{
    size_t at = 0;
    while (at <= v.size()) {
        size_t e = v.find(',', at);
        if (e == std::string::npos)
            e = v.size();
        std::string t = trim_ows(v.substr(at, e - at));
        for (char& c : t)
            c = lower(c);
        if (t == tok)
            return true;
        at = e + 1;
    }
    return false;
}

}

const std::string* HttpResponse::header(const std::string& name) const
{
    for (const auto& h : headers)
        if (h.first == name)
            return &h.second;
    return nullptr;
}

void HttpParser::reset(bool head_request, bool icy)
{
    st_ = St::Head;
    r_ = HttpResponse();
    line_.clear();
    head_req_ = head_request;
    icy_ = icy;
    keep_ = started_ = false;
    left_ = 0;
    info_ = trailers_ = 0;
    error_ = "";
}

HttpParser::Ev HttpParser::fail(const char* why)
{
    st_ = St::Error;
    error_ = why;
    keep_ = false;
    return Ev::Error;
}

bool HttpParser::head_done()
{
    size_t at = 0, n = 0;
    std::string& h = line_;
    auto next = [&](std::string& l) {
        size_t e = h.find("\r\n", at);
        if (e == std::string::npos)
            return false;
        l = h.substr(at, e - at);
        at = e + 2;
        return true;
    };
    std::string l;
    if (!next(l))
        return false;
    if (icy_ && l.compare(0, 4, "ICY ") == 0)
        l.replace(0, 3, "HTTP/1.0");
    if (l.size() < 12 || l.compare(0, 7, "HTTP/1.") != 0 || (l[7] != '0' && l[7] != '1') || l[8] != ' ')
        return false;
    r_.minor = l[7] - '0';
    for (int i = 9; i < 12; i++)
        if (l[i] < '0' || l[i] > '9')
            return false;
    r_.status = (l[9] - '0') * 100 + (l[10] - '0') * 10 + (l[11] - '0');
    if (r_.status < 100 || (l.size() > 12 && l[12] != ' '))
        return false;
    r_.reason = l.size() > 13 ? l.substr(13) : "";
    while (next(l)) {
        if (l.empty())
            break;
        if (l[0] == ' ' || l[0] == '\t' || ++n > 100)
            return false;
        size_t c = l.find(':');
        if (c == std::string::npos || c == 0)
            return false;
        std::string name = l.substr(0, c);
        for (char& ch : name) {
            if (!token_char(ch))
                return false;
            ch = lower(ch);
        }
        r_.headers.emplace_back(name, trim_ows(l.substr(c + 1)));
    }
    return true;
}

HttpParser::Ev HttpParser::feed(const uint8_t* p, size_t n, size_t max_body, size_t& used, const uint8_t*& body,
                                size_t& body_n)
{
    used = 0;
    body = nullptr;
    body_n = 0;
    while (used < n || st_ == St::Done) {
        switch (st_) {
        case St::Head: {
            started_ = true;
            while (used < n) {
                line_ += (char)p[used++];
                if (line_.size() >= 4 && line_.compare(line_.size() - 4, 4, "\r\n\r\n") == 0)
                    break;
                if (line_.size() > kHttpHeadCap)
                    return fail("head too long");
            }
            if (line_.size() < 4 || line_.compare(line_.size() - 4, 4, "\r\n\r\n") != 0)
                return Ev::Need;
            if (!head_done())
                return fail("bad head");
            line_.clear();
            if (r_.status >= 100 && r_.status < 200) {
                if (r_.status == 101)
                    return fail("upgrade");
                if (++info_ > kHttpInfoCap)
                    return fail("too many 1xx replies");
                r_ = HttpResponse();
                continue;
            }
            const std::string* te = r_.header("transfer-encoding");
            const std::string* conn = r_.header("connection");
            keep_ = r_.minor == 1 && !(conn && has_token(*conn, "close"));
            bool none = head_req_ || r_.status == 204 || r_.status == 304;
            int64_t len = -1;
            int tes = 0;
            for (const auto& h : r_.headers)
                tes += h.first == "transfer-encoding";
            if (tes > 1)
                return fail("transfer-encoding twice");
            if (te && r_.header("content-length"))
                keep_ = false;
            for (const auto& h : r_.headers)
                if (h.first == "content-length") {
                    int64_t v;
                    if (!digits(h.second, v) || (len >= 0 && v != len))
                        return fail("bad content-length");
                    len = v;
                }
            if (none) {
                st_ = St::Done;
                if (len >= 0)
                    r_.length = len;
            } else if (te) {
                std::string t = trim_ows(*te);
                for (char& c : t)
                    c = lower(c);
                if (t != "chunked")
                    return fail("transfer-encoding");
                st_ = St::ChunkSize;
            } else if (len >= 0) {
                r_.length = len;
                left_ = (uint64_t)len;
                st_ = len ? St::Fixed : St::Done;
            } else {
                keep_ = false;
                st_ = St::Close;
            }
            if (const std::string* cr = r_.header("content-range"))
                http_content_range(*cr, r_.range_start, r_.range_end, r_.range_total);
            return Ev::Head;
        }
        case St::Fixed: {
            size_t k = std::min<uint64_t>({left_, (uint64_t)(n - used), (uint64_t)max_body});
            if (!k)
                return Ev::Need;
            body = p + used;
            body_n = k;
            used += k;
            left_ -= k;
            if (!left_)
                st_ = St::Done;
            return Ev::Body;
        }
        case St::Close: {
            size_t k = std::min(n - used, max_body);
            if (!k)
                return Ev::Need;
            body = p + used;
            body_n = k;
            used += k;
            return Ev::Body;
        }
        case St::ChunkSize:
        case St::Trailer:
        case St::ChunkEnd: {
            while (used < n) {
                char c = (char)p[used++];
                line_ += c;
                if (line_.size() > 1024)
                    return fail("chunk line too long");
                if (c == '\n')
                    break;
            }
            if (line_.empty() || line_.back() != '\n')
                return Ev::Need;
            if (line_.size() < 2 || line_[line_.size() - 2] != '\r')
                return fail("bad chunk line");
            std::string l = line_.substr(0, line_.size() - 2);
            line_.clear();
            if (st_ == St::ChunkEnd) {
                if (!l.empty())
                    return fail("bad chunk end");
                st_ = St::ChunkSize;
                continue;
            }
            if (st_ == St::Trailer) {
                if (l.empty())
                    st_ = St::Done;
                else if (++trailers_ > 100)
                    return fail("too many trailer lines");
                continue;
            }
            size_t semi = l.find(';');
            std::string hex = trim_ows(semi == std::string::npos ? l : l.substr(0, semi));
            if (hex.empty() || hex.size() > 15)
                return fail("bad chunk size");
            uint64_t v = 0;
            for (char h : hex) {
                int d = h >= '0' && h <= '9' ? h - '0' : lower(h) >= 'a' && lower(h) <= 'f' ? lower(h) - 'a' + 10 : -1;
                if (d < 0)
                    return fail("bad chunk size");
                v = v << 4 | (uint64_t)d;
            }
            left_ = v;
            st_ = v ? St::ChunkData : St::Trailer;
            continue;
        }
        case St::ChunkData: {
            size_t k = std::min<uint64_t>({left_, (uint64_t)(n - used), (uint64_t)max_body});
            if (!k)
                return Ev::Need;
            body = p + used;
            body_n = k;
            used += k;
            left_ -= k;
            if (!left_)
                st_ = St::ChunkEnd;
            return Ev::Body;
        }
        case St::Done:
            return Ev::Done;
        case St::Error:
            return Ev::Error;
        }
    }
    return Ev::Need;
}

HttpParser::Ev HttpParser::eof()
{
    if (st_ == St::Close || st_ == St::Done) {
        st_ = St::Done;
        return Ev::Done;
    }
    return fail(st_ == St::Head && line_.empty() ? "closed before a reply" : "closed mid reply");
}

std::string http_request(const std::string& method, const std::string& host, const std::string& target,
                         const HttpHeaders& extra, int64_t range_from, int64_t range_to, int64_t body_size)
{
    std::string s = method + " " + target + " HTTP/1.1\r\nHost: " + host + "\r\n";
    bool agent = false, accept = false;
    for (const auto& h : extra) {
        std::string l;
        for (char c : h.first)
            l += lower(c);
        agent = agent || l == "user-agent";
        accept = accept || l == "accept-encoding";
        s += h.first + ": " + h.second + "\r\n";
    }
    if (!agent)
        s += "User-Agent: funeOS\r\n";
    if (!accept)
        s += "Accept-Encoding: identity\r\n";
    if (range_from >= 0)
        s += "Range: bytes=" + std::to_string(range_from) + "-" + (range_to >= 0 ? std::to_string(range_to) : "") + "\r\n";
    if (body_size >= 0 && (body_size > 0 || method == "POST" || method == "PUT" || method == "PATCH"))
        s += "Content-Length: " + std::to_string(body_size) + "\r\n";
    s += "\r\n";
    return s;
}

bool http_header_ok(const std::string& name, const std::string& value)
{
    if (name.empty())
        return false;
    std::string l;
    for (char c : name) {
        if (!token_char(c))
            return false;
        l += lower(c);
    }
    if (l == "host" || l == "content-length" || l == "transfer-encoding" || l == "range" || l == "expect" ||
        l == "upgrade" || l == "te")
        return false;
    for (char c : value)
        if (c == '\r' || c == '\n' || c == '\0')
            return false;
    return true;
}

bool http_content_range(const std::string& v, int64_t& start, int64_t& end, int64_t& total)
{
    start = end = total = -1;
    if (v.compare(0, 6, "bytes ") != 0)
        return false;
    size_t dash = v.find('-', 6), slash = v.find('/', 6);
    if (dash == std::string::npos || slash == std::string::npos || dash > slash)
        return false;
    int64_t a, b, t = -1;
    if (!digits(v.substr(6, dash - 6), a) || !digits(v.substr(dash + 1, slash - dash - 1), b) || b < a)
        return false;
    std::string tt = v.substr(slash + 1);
    if (tt != "*" && (!digits(tt, t) || t <= b))
        return false;
    start = a;
    end = b;
    total = t;
    return true;
}

bool http_date(const std::string& v, int64_t& utc_s)
{
    static const char* const mon[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                      "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    if (v.size() != 29 || v[3] != ',' || v[4] != ' ' || v[7] != ' ' || v[11] != ' ' || v[16] != ' ' || v[19] != ':' ||
        v[22] != ':' || v[25] != ' ' || v.compare(26, 3, "GMT") != 0)
        return false;
    auto num = [&](size_t at, size_t len, int& out) {
        out = 0;
        for (size_t i = at; i < at + len; i++) {
            if (v[i] < '0' || v[i] > '9')
                return false;
            out = out * 10 + (v[i] - '0');
        }
        return true;
    };
    int d, y, h, mi, s, m = -1;
    if (!num(5, 2, d) || !num(12, 4, y) || !num(17, 2, h) || !num(20, 2, mi) || !num(23, 2, s))
        return false;
    for (int i = 0; i < 12; i++)
        if (v.compare(8, 3, mon[i]) == 0)
            m = i;
    if (m < 0 || d < 1 || d > 31 || h > 23 || mi > 59 || s > 60 || y < 1970)
        return false;
    int yy = y - (m < 2), era = yy / 400, yoe = yy - era * 400;
    int doy = (153 * (m + (m > 1 ? -2 : 10)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = (int64_t)era * 146097 + doe - 719468;
    utc_s = days * 86400 + h * 3600 + mi * 60 + s;
    return true;
}

}
