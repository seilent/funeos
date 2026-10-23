#include "dns.h"

#include <algorithm>

#include "url.h"

namespace fd {

namespace {

uint16_t be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

bool same_name(const std::string& a, const std::string& b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); i++)
        if (lower(a[i]) != lower(b[i]))
            return false;
    return true;
}

bool read_name(const uint8_t* p, size_t n, size_t& at, std::string& out)
{
    out.clear();
    size_t i = at;
    bool jumped = false;
    int hops = 0;
    for (;;) {
        if (i >= n)
            return false;
        uint8_t len = p[i];
        if ((len & 0xc0) == 0xc0) {
            if (i + 1 >= n || ++hops > 16)
                return false;
            if (!jumped)
                at = i + 2;
            jumped = true;
            i = (size_t)(len & 0x3f) << 8 | p[i + 1];
            continue;
        }
        if (len & 0xc0)
            return false;
        if (len == 0) {
            if (!jumped)
                at = i + 1;
            return true;
        }
        if (i + 1 + len > n || out.size() + len + 1 > 255)
            return false;
        if (!out.empty())
            out += '.';
        out.append((const char*)p + i + 1, len);
        i += 1 + len;
    }
}

}

bool dns_name_ok(const std::string& name)
{
    if (name.empty() || name.size() > 253)
        return false;
    size_t label = 0;
    for (char c : name) {
        if (c == '.') {
            if (label == 0)
                return false;
            label = 0;
            continue;
        }
        char l = lower(c);
        if (!((l >= 'a' && l <= 'z') || (l >= '0' && l <= '9') || l == '-' || l == '_') || ++label > 63)
            return false;
    }
    return label > 0;
}

size_t dns_query(uint8_t* out, size_t cap, uint16_t id, const std::string& name)
{
    if (!dns_name_ok(name) || cap < 12 + name.size() + 2 + 4 + 11)
        return 0;
    size_t at = 0;
    auto put16 = [&](uint16_t v) {
        out[at++] = (uint8_t)(v >> 8);
        out[at++] = (uint8_t)v;
    };
    put16(id);
    put16(0x0100);
    put16(1);
    put16(0);
    put16(0);
    put16(1);
    size_t b = 0;
    while (b <= name.size()) {
        size_t e = name.find('.', b);
        if (e == std::string::npos)
            e = name.size();
        out[at++] = (uint8_t)(e - b);
        for (size_t k = b; k < e; k++)
            out[at++] = (uint8_t)name[k];
        b = e + 1;
    }
    out[at++] = 0;
    put16(1);
    put16(1);
    out[at++] = 0;
    put16(41);
    put16(kDnsEdns);
    put16(0);
    put16(0);
    put16(0);
    return at;
}

bool dns_parse(const uint8_t* p, size_t n, uint16_t id, const std::string& name, DnsAnswer& a)
{
    a = DnsAnswer();
    if (n < 12 || be16(p) != id)
        return false;
    uint16_t flags = be16(p + 2);
    if (!(flags & 0x8000) || (flags >> 11 & 15) != 0)
        return false;
    if (be16(p + 4) != 1)
        return false;
    size_t at = 12;
    std::string q;
    if (!read_name(p, n, at, q) || at + 4 > n || !same_name(q, name) || be16(p + at) != 1 || be16(p + at + 2) != 1)
        return false;
    at += 4;
    a.rcode = flags & 15;
    a.truncated = flags & 0x0200;
    struct Rec {
        std::string owner, cname;
        uint16_t type;
        uint32_t ttl, addr;
    };
    std::vector<Rec> recs;
    uint16_t an = be16(p + 6);
    for (uint16_t i = 0; i < an; i++) {
        Rec r;
        if (!read_name(p, n, at, r.owner) || at + 10 > n)
            return false;
        r.type = be16(p + at);
        uint16_t cls = be16(p + at + 2);
        r.ttl = be32(p + at + 4);
        uint16_t len = be16(p + at + 8);
        at += 10;
        if (at + len > n)
            return false;
        r.addr = 0;
        if (cls == 1 && r.type == 1 && len == 4) {
            r.addr = be32(p + at);
            recs.push_back(r);
        } else if (cls == 1 && r.type == 5) {
            size_t c = at;
            if (!read_name(p, n, c, r.cname) || c > at + len)
                return false;
            recs.push_back(r);
        }
        at += len;
    }
    std::string target = name;
    uint32_t ttl = kDnsTtlCapS;
    for (int hop = 0; hop < 16; hop++) {
        bool moved = false;
        for (const Rec& r : recs)
            if (r.type == 5 && same_name(r.owner, target)) {
                target = r.cname;
                ttl = std::min(ttl, r.ttl);
                moved = true;
                break;
            }
        if (!moved)
            break;
    }
    uint32_t attl = kDnsTtlCapS;
    for (const Rec& r : recs)
        if (r.type == 1 && same_name(r.owner, target)) {
            a.addrs.push_back(r.addr);
            attl = std::min(attl, r.ttl);
        }
    a.ttl = std::min(ttl, attl);
    if (a.addrs.empty() && !same_name(target, name))
        a.tail = target;
    return true;
}

std::vector<uint32_t> resolv_servers(const std::string& text)
{
    std::vector<uint32_t> out;
    size_t at = 0;
    while (at < text.size()) {
        size_t e = text.find('\n', at);
        if (e == std::string::npos)
            e = text.size();
        std::string l = text.substr(at, e - at);
        at = e + 1;
        size_t h = l.find_first_of("#;");
        if (h != std::string::npos)
            l.resize(h);
        size_t k = l.find_first_not_of(" \t");
        if (k == std::string::npos || l.compare(k, 10, "nameserver") != 0)
            continue;
        k += 10;
        if (k >= l.size() || (l[k] != ' ' && l[k] != '\t'))
            continue;
        size_t b = l.find_first_not_of(" \t", k);
        if (b == std::string::npos)
            continue;
        size_t f = l.find_first_of(" \t\r", b);
        uint32_t ip;
        if (ipv4_parse(l.substr(b, f == std::string::npos ? std::string::npos : f - b), ip) &&
            std::find(out.begin(), out.end(), ip) == out.end())
            out.push_back(ip);
    }
    return out;
}

}
