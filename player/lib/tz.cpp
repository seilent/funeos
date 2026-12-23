#include "tz.h"

#include <algorithm>
#include <climits>
#include <cstddef>

#include "tzdata.h"

namespace fd::tz {
namespace {

using tzdata::Change;
using tzdata::kChanges;
using tzdata::kLinks;
using tzdata::kZones;

struct Date {
    char kind;
    int a, b, c;
    int32_t at;
};

struct Rule {
    int32_t std, dst;
    bool summer, ok;
    Date start, end;
};

constexpr bool alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
constexpr bool digit(char c) { return c >= '0' && c <= '9'; }

struct Reader {
    const char* s;
    size_t p;
    bool ok;

    constexpr char at() const { return s[p]; }

    constexpr void skip(char c)
    {
        if (at() == c)
            p++;
        else
            ok = false;
    }

    constexpr void name()
    {
        if (at() == '<') {
            while (at() && at() != '>')
                p++;
            skip('>');
            return;
        }
        size_t b = p;
        while (alpha(at()))
            p++;
        if (p - b < 3)
            ok = false;
    }

    constexpr int num()
    {
        if (!digit(at())) {
            ok = false;
            return 0;
        }
        int n = 0;
        while (digit(at()))
            n = n * 10 + (s[p++] - '0');
        return n;
    }

    constexpr int32_t hms()
    {
        int32_t sign = 1;
        if (at() == '+' || at() == '-')
            sign = s[p++] == '-' ? -1 : 1;
        int32_t v = num() * 3600;
        if (at() == ':') {
            p++;
            v += num() * 60;
            if (at() == ':') {
                p++;
                v += num();
            }
        }
        return sign * v;
    }

    constexpr Date date()
    {
        Date d{'N', 0, 0, 0, 7200};
        if (at() == 'M') {
            p++;
            d.kind = 'M';
            d.a = num();
            skip('.');
            d.b = num();
            skip('.');
            d.c = num();
            if (d.a < 1 || d.a > 12 || d.b < 1 || d.b > 5 || d.c < 0 || d.c > 6)
                ok = false;
        } else {
            if (at() == 'J') {
                p++;
                d.kind = 'J';
            }
            d.a = num();
            if (d.kind == 'J' ? d.a < 1 || d.a > 365 : d.a > 365)
                ok = false;
        }
        if (at() == '/') {
            p++;
            d.at = hms();
        }
        return d;
    }
};

constexpr Rule parse(const char* s)
{
    Reader r{s, 0, true};
    Rule u{0, 0, false, true, {}, {}};
    r.name();
    u.std = -r.hms();
    if (r.ok && r.at()) {
        r.name();
        u.summer = true;
        u.dst = u.std + 3600;
        if (r.at() && r.at() != ',')
            u.dst = -r.hms();
        r.skip(',');
        u.start = r.date();
        r.skip(',');
        u.end = r.date();
    }
    u.ok = r.ok && !r.at();
    return u;
}

constexpr int kZoneCount = (int)(sizeof kZones / sizeof kZones[0]);

struct Rules {
    Rule r[kZoneCount];
};

constexpr Rules parse_all()
{
    Rules out{};
    for (int i = 0; i < kZoneCount; i++)
        out.r[i] = parse(kZones[i].rule);
    return out;
}

constexpr Rules kRules = parse_all();

constexpr bool all_ok()
{
    for (int i = 0; i < kZoneCount; i++)
        if (!kRules.r[i].ok)
            return false;
    return true;
}

static_assert(all_ok(), "every tzdata rule parses");

int64_t days_from(int64_t y, int m, int d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

int64_t year_of(int64_t t)
{
    int64_t z = (t >= 0 ? t : t - 86399) / 86400 + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    return yoe + era * 400 + (mp >= 10);
}

bool leap(int64_t y) { return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0); }

int64_t day_of(int64_t y, const Date& d)
{
    if (d.kind == 'N')
        return days_from(y, 1, 1) + d.a;
    if (d.kind == 'J')
        return days_from(y, 1, 1) + d.a - 1 + (leap(y) && d.a >= 60 ? 1 : 0);
    int64_t first = days_from(y, d.a, 1);
    int64_t n = 1 + ((d.c - (first + 4) % 7) % 7 + 7) % 7 + 7 * (d.b - 1);
    int64_t len = days_from(y + (d.a == 12), d.a % 12 + 1, 1) - first;
    if (n > len)
        n -= 7;
    return first + n - 1;
}

struct Step {
    int64_t at, order;
    int32_t off;
};

int steps(const Rule& u, int64_t t, Step (&out)[8])
{
    int64_t y = year_of(t);
    int n = 0;
    for (int64_t k = y - 1; k <= y + 2; k++) {
        out[n++] = {day_of(k, u.start) * 86400 + u.start.at - u.std, k * 2, u.dst};
        out[n++] = {day_of(k, u.end) * 86400 + u.end.at - u.dst, k * 2 + 1, u.std};
    }
    std::sort(out, out + n, [](const Step& a, const Step& b) { return a.at != b.at ? a.at < b.at : a.order < b.order; });
    return n;
}

int32_t rule_offset(const Rule& u, int64_t t)
{
    if (!u.summer)
        return u.std;
    Step s[8];
    int n = steps(u, t, s);
    int32_t off = s[0].off;
    for (int i = 0; i < n && s[i].at <= t; i++)
        off = s[i].off;
    return off;
}

int64_t rule_next(const Rule& u, int64_t t)
{
    if (!u.summer)
        return INT64_MAX;
    int32_t cur = rule_offset(u, t);
    Step s[8];
    int n = steps(u, t, s);
    for (int i = 0; i < n; i++)
        if (s[i].at > t && rule_offset(u, s[i].at) != cur)
            return s[i].at;
    return INT64_MAX;
}

const Change* after(const Change* b, const Change* e, int64_t t)
{
    return std::upper_bound(b, e, t, [](int64_t v, const Change& c) { return v < c.at; });
}

}

int zone_of(std::string_view id)
{
    for (int i = 0; i < kZoneCount; i++)
        if (id == kZones[i].id)
            return i;
    for (const auto& l : kLinks)
        if (id == l.from)
            return l.zone;
    return -1;
}

int32_t offset_at(int zone, int64_t utc)
{
    const auto& z = kZones[zone];
    if (z.count) {
        const Change *b = kChanges + z.first, *e = b + z.count;
        if (utc < b->at)
            return z.base;
        const Change* n = after(b, e, utc);
        if (n != e)
            return (n - 1)->off;
    }
    return rule_offset(kRules.r[zone], utc);
}

int64_t next_change(int zone, int64_t utc)
{
    const auto& z = kZones[zone];
    int64_t from = utc;
    if (z.count) {
        const Change *b = kChanges + z.first, *e = b + z.count;
        const Change* n = after(b, e, utc);
        if (n != e)
            return n->at;
        from = std::max(utc, (e - 1)->at);
    }
    return rule_next(kRules.r[zone], from);
}

Local from_local(int zone, int64_t local)
{
    int32_t a = offset_at(zone, local - 86400), b = offset_at(zone, local + 86400);
    bool fa = offset_at(zone, local - a) == a, fb = offset_at(zone, local - b) == b;
    if (fa && fb)
        return a >= b ? Local{local - a, a} : Local{local - b, b};
    if (fa)
        return {local - a, a};
    if (fb)
        return {local - b, b};
    return {local - a, b};
}

std::vector<uint8_t> place_meta(const Place& p)
{
    std::vector<uint8_t> m{'P', 'L', 'C', '1', (uint8_t)p.id.size()};
    m.insert(m.end(), p.id.begin(), p.id.end());
    for (int i = 0; i < 8; i++)
        m.push_back((uint8_t)((uint64_t)p.at >> (8 * i)));
    return m;
}

Place meta_place(const std::vector<uint8_t>& m)
{
    if (m.size() < 5 || m[0] != 'P' || m[1] != 'L' || m[2] != 'C' || m[3] != '1' || m.size() != 13u + m[4])
        return {};
    Place p;
    p.id.assign(m.begin() + 5, m.begin() + 5 + m[4]);
    uint64_t at = 0;
    for (int i = 0; i < 8; i++)
        at |= (uint64_t)m[5 + m[4] + i] << (8 * i);
    p.at = (int64_t)at;
    return p;
}

}
