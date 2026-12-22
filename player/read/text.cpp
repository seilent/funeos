#include "text.h"

#include <cstring>

#include "../lib/hidden.h"
#include "../lib/util.h"

namespace fd {

int Utf8Step::put(uint8_t b, uint32_t* out)
{
    int k = 0;
    if (need) {
        if (b >= lo && b <= hi) {
            cp = cp << 6 | (b & 0x3F);
            lo = 0x80;
            hi = 0xBF;
            if (--need)
                return 0;
            out[0] = cp;
            return 1;
        }
        need = 0;
        lo = 0x80;
        hi = 0xBF;
        out[k++] = kBadCode;
    }
    if (b < 0x80) {
        out[k++] = b;
    } else if (b >= 0xC2 && b <= 0xDF) {
        need = 1;
        cp = b & 0x1F;
    } else if (b >= 0xE0 && b <= 0xEF) {
        need = 2;
        cp = b & 0x0F;
        lo = b == 0xE0 ? 0xA0 : 0x80;
        hi = b == 0xED ? 0x9F : 0xBF;
    } else if (b >= 0xF0 && b <= 0xF4) {
        need = 3;
        cp = b & 0x07;
        lo = b == 0xF0 ? 0x90 : 0x80;
        hi = b == 0xF4 ? 0x8F : 0xBF;
    } else {
        out[k++] = kBadCode;
    }
    return k;
}

bool Utf8Step::flush(uint32_t* out)
{
    if (!need)
        return false;
    need = 0;
    lo = 0x80;
    hi = 0xBF;
    *out = kBadCode;
    return true;
}

uint32_t utf8_take(const uint8_t*& p, const uint8_t* end)
{
    uint32_t c = *p++;
    if (c < 0x80)
        return c;
    int need;
    uint8_t lo = 0x80, hi = 0xBF;
    if (c >= 0xC2 && c <= 0xDF) {
        need = 1;
        c &= 0x1F;
    } else if (c >= 0xE0 && c <= 0xEF) {
        need = 2;
        if (c == 0xE0)
            lo = 0xA0;
        if (c == 0xED)
            hi = 0x9F;
        c &= 0x0F;
    } else if (c >= 0xF0 && c <= 0xF4) {
        need = 3;
        if (c == 0xF0)
            lo = 0x90;
        if (c == 0xF4)
            hi = 0x8F;
        c &= 0x07;
    } else {
        return kBadCode;
    }
    for (int i = 0; i < need; i++) {
        if (p >= end || *p < lo || *p > hi)
            return kBadCode;
        c = c << 6 | (*p++ & 0x3F);
        lo = 0x80;
        hi = 0xBF;
    }
    return c;
}

uint32_t utf8_emit(uint32_t c, char* o)
{
    if ((c >= 0xD800 && c <= 0xDFFF) || c > 0x10FFFF)
        c = kBadCode;
    if (c < 0x80) {
        o[0] = (char)c;
        return 1;
    }
    if (c < 0x800) {
        o[0] = (char)(0xC0 | c >> 6);
        o[1] = (char)(0x80 | (c & 0x3F));
        return 2;
    }
    if (c < 0x10000) {
        o[0] = (char)(0xE0 | c >> 12);
        o[1] = (char)(0x80 | (c >> 6 & 0x3F));
        o[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | c >> 18);
    o[1] = (char)(0x80 | (c >> 12 & 0x3F));
    o[2] = (char)(0x80 | (c >> 6 & 0x3F));
    o[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

bool utf8_strict(const char* s, size_t n)
{
    const uint8_t* p = (const uint8_t*)s;
    const uint8_t* end = p + n;
    while (p < end) {
        const uint8_t* at = p;
        if (utf8_take(p, end) == kBadCode && !(end - at >= 3 && memcmp(at, "\xEF\xBF\xBD", 3) == 0))
            return false;
    }
    return true;
}

void Shown::add(std::string_view s)
{
    const uint8_t* p = (const uint8_t*)s.data();
    const uint8_t* end = p + s.size();
    while (p < end && !full) {
        uint32_t c = utf8_take(p, end);
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f') {
            space = n > 0;
            continue;
        }
        if (text_mark(c))
            continue;
        char u[4];
        uint32_t k = utf8_emit(c, u);
        uint32_t t = c == 0x1f3f4 ? (uint32_t)text_flag_tags((const char*)p, (const char*)end) : 0;
        uint32_t lead = space ? 1 : 0;
        if (n + lead + k + t > cap) {
            full = true;
            break;
        }
        if (lead)
            b[n++] = ' ';
        space = false;
        memcpy(b + n, u, k);
        n += k;
        memcpy(b + n, p, t);
        n += t;
        p += t;
    }
}

size_t shown_cut(const char* s, size_t n, char* out, size_t cap)
{
    Shown t;
    t.cap = (uint32_t)(cap < kShownMax ? cap : kShownMax);
    t.add(std::string_view(s, n));
    memcpy(out, t.b, t.n);
    return t.n;
}

bool ascii_ieq(std::string_view a, std::string_view b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); i++)
        if (ascii_lower((uint8_t)a[i]) != ascii_lower((uint8_t)b[i]))
            return false;
    return true;
}

bool ascii_has(std::string_view hay, std::string_view needle)
{
    if (needle.empty())
        return true;
    for (size_t i = 0; i + needle.size() <= hay.size(); i++)
        if (ascii_ieq(hay.substr(i, needle.size()), needle))
            return true;
    return false;
}

bool word_in(std::string_view list, std::string_view word)
{
    size_t i = 0;
    while (i < list.size()) {
        while (i < list.size() && ascii_space((uint8_t)list[i]))
            i++;
        size_t a = i;
        while (i < list.size() && !ascii_space((uint8_t)list[i]))
            i++;
        if (i > a && ascii_ieq(list.substr(a, i - a), word))
            return true;
    }
    return false;
}

std::string_view trim_space(std::string_view s)
{
    size_t a = 0, b = s.size();
    while (a < b && ascii_space((uint8_t)s[a]))
        a++;
    while (b > a && ascii_space((uint8_t)s[b - 1]))
        b--;
    return s.substr(a, b - a);
}

uint32_t type_key(std::string_view name)
{
    char low[kXmlName];
    size_t n = name.size() < sizeof low ? name.size() : sizeof low;
    for (size_t i = 0; i < n; i++)
        low[i] = (char)ascii_lower((uint8_t)name[i]);
    uint32_t h = (uint32_t)hash64(std::string_view(low, n), 1);
    return h ? h : 1;
}

uint32_t class_key(std::string_view name)
{
    uint32_t h = (uint32_t)hash64(name, 2);
    return h ? h : 1;
}

}
