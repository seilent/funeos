#include "glyph.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

namespace fd {

namespace {

constexpr int kBox = 32;
constexpr int kStroke = 4;
constexpr int kSub = 4;
constexpr int kQ = 16;
constexpr double kMiterLimit = 2.0;

struct Def {
    const char* name;
    bool fill;
    const char* d;
};

const Def kGlyphs[] = {
    {"back", false, "M 28 16 L 5 16 M 14 7 L 5 16 L 14 25"},
    {"play", true, "M 9 5 L 27 16 L 9 27 Z"},
    {"pause", true, "M 7 5 H 13 V 27 H 7 Z M 19 5 H 25 V 27 H 19 Z"},
    {"next", true, "M 5 5 L 21 16 L 5 27 Z M 23 5 H 27 V 27 H 23 Z"},
    {"previous", true, "M 27 5 L 11 16 L 27 27 Z M 5 5 H 9 V 27 H 5 Z"},
    {"shuffle", false, "M 4 9 H 10 L 22 23 H 28 M 4 23 H 10 L 22 9 H 28 M 24 5 L 28 9 L 24 13 M 24 19 L 28 23 L 24 27"},
    {"repeat", false, "M 23 9 A 10 10 0 1 0 26 16 M 18 4 L 23 9 L 18 14"},
    {"repeatOne", false, "M 23 9 A 10 10 0 1 0 26 16 M 18 4 L 23 9 L 18 14 M 13 13 L 16 11 V 21"},
    {"heart", true, "M 16 28 L 5.5 17 A 7 7 0 0 1 16 9 A 7 7 0 0 1 26.5 17 Z"},
    {"plus", false, "M 16 4 V 28 M 4 16 H 28"},
    {"minus", false, "M 4 16 H 28"},
    {"bluetooth", false, "M 8 10 L 24 22 L 16 29 V 3 L 24 10 L 8 22"},
    {"battery", false, "M 3 9 H 25 V 23 H 3 Z M 27 13 V 19"},
    {"wifiDot", true, "M 28 28 H 21 A 7 7 0 0 1 28 21 Z"},
    {"wifiArc1", false, "M 14 28 A 14 14 0 0 1 28 14"},
    {"wifiArc2", false, "M 6 28 A 22 22 0 0 1 28 6"},
    {"micHead", true, "M 12 7 A 4 4 0 0 1 20 7 V 17.5 A 4 4 0 0 1 12 17.5 Z"},
    {"micBase", true,
     "M 8 12.6 V 17.4 A 8 8 0 0 0 24 17.4 V 12.6 H 21.8 V 17.4 A 5.8 5.8 0 0 1 10.2 17.4 V 12.6 Z M 14.85 25.3 V 27.6 H 17.15 V "
     "25.3 Z M 11.5 27.6 V 30 H 20.5 V 27.6 Z"},
};

struct Pt {
    int64_t x, y;
};

struct Sub {
    std::vector<Pt> p;
    bool closed = false;
};

int64_t q(double v) { return (int64_t)std::llround(v * (1 << kQ)); }

void arc(Sub& s, double x1, double y1, double r, bool large, bool sweep, double x2, double y2)
{
    double dx = (x1 - x2) / 2, dy = (y1 - y2) / 2;
    double l = (dx * dx + dy * dy) / (r * r);
    if (l > 1)
        r *= std::sqrt(l);
    double num = r * r * r * r - r * r * dy * dy - r * r * dx * dx;
    double den = r * r * dy * dy + r * r * dx * dx;
    double co = den > 0 && num > 0 ? std::sqrt(num / den) : 0;
    if (large == sweep)
        co = -co;
    double cxp = co * dy, cyp = -co * dx;
    double cx = cxp + (x1 + x2) / 2, cy = cyp + (y1 + y2) / 2;
    double t1 = std::atan2((dy - cyp) / r, (dx - cxp) / r);
    double dt = std::atan2((-dy - cyp) / r, (-dx - cxp) / r) - t1;
    if (!sweep && dt > 0)
        dt -= 2 * M_PI;
    if (sweep && dt < 0)
        dt += 2 * M_PI;
    int n = std::max(2, (int)std::ceil(std::fabs(dt) / (M_PI / 24)));
    for (int i = 1; i <= n; i++) {
        double t = t1 + dt * i / n;
        s.p.push_back({q(cx + r * std::cos(t)), q(cy + r * std::sin(t))});
    }
}

std::vector<Sub> parse(const char* d)
{
    std::vector<Sub> out;
    double x = 0, y = 0;
    const char* s = d;
    auto num = [&]() {
        char* e = nullptr;
        double v = strtod(s, &e);
        s = e;
        return v;
    };
    while (*s) {
        while (*s == ' ')
            s++;
        char c = *s;
        if (!c)
            break;
        s++;
        if (c == 'M') {
            x = num();
            y = num();
            out.push_back({});
            out.back().p.push_back({q(x), q(y)});
        } else if (c == 'L') {
            x = num();
            y = num();
            out.back().p.push_back({q(x), q(y)});
        } else if (c == 'H') {
            x = num();
            out.back().p.push_back({q(x), q(y)});
        } else if (c == 'V') {
            y = num();
            out.back().p.push_back({q(x), q(y)});
        } else if (c == 'A') {
            double r = num();
            num();
            num();
            bool large = num() != 0, sweep = num() != 0;
            double nx = num(), ny = num();
            arc(out.back(), x, y, r, large, sweep, nx, ny);
            x = nx;
            y = ny;
        } else if (c == 'Z') {
            out.back().closed = true;
        }
    }
    return out;
}

struct Quad {
    Pt v[4];
    int n;
};

int winding(const Pt* v, size_t n, int64_t x, int64_t y)
{
    int wind = 0;
    for (size_t i = 0; i < n; i++) {
        const Pt& a = v[i];
        const Pt& b = v[(i + 1) % n];
        int64_t cr = (b.x - a.x) * (y - a.y) - (x - a.x) * (b.y - a.y);
        if (a.y <= y) {
            if (b.y > y && cr > 0)
                wind++;
        } else if (b.y <= y && cr < 0) {
            wind--;
        }
    }
    return wind;
}

struct Seg {
    Pt a, b;
    double ux, uy, len;
};

struct Shape {
    bool fill;
    std::vector<Sub> subs;
    std::vector<Seg> segs;
    std::vector<Quad> joins;
};

void stroke(Shape& sh, double hw)
{
    for (const Sub& s : sh.subs) {
        size_t n = s.p.size();
        size_t first = sh.segs.size();
        size_t count = s.closed ? n : n - 1;
        for (size_t i = 0; i < count; i++) {
            Pt a = s.p[i], b = s.p[(i + 1) % n];
            double dx = (double)(b.x - a.x), dy = (double)(b.y - a.y);
            double len = std::sqrt(dx * dx + dy * dy);
            if (len <= 0)
                continue;
            sh.segs.push_back({a, b, dx / len, dy / len, len});
        }
        size_t m = sh.segs.size() - first;
        for (size_t i = 0; i + 1 < m || (s.closed && i < m && m > 1); i++) {
            const Seg& s1 = sh.segs[first + i];
            const Seg& s2 = sh.segs[first + (i + 1) % m];
            double cr = s1.ux * s2.uy - s1.uy * s2.ux;
            double dot = s1.ux * s2.ux + s1.uy * s2.uy;
            if (std::fabs(cr) < 1e-9 && dot > 0)
                continue;
            double side = cr > 0 ? -1 : 1;
            double n1x = -s1.uy * side, n1y = s1.ux * side;
            double n2x = -s2.uy * side, n2y = s2.ux * side;
            Pt v = s1.b;
            double h = hw * (1 << kQ);
            Pt a{v.x + (int64_t)(n1x * h), v.y + (int64_t)(n1y * h)};
            Pt b{v.x + (int64_t)(n2x * h), v.y + (int64_t)(n2y * h)};
            double mx = n1x + n2x, my = n1y + n2y;
            double ml = std::sqrt(mx * mx + my * my);
            double c = ml / 2;
            Quad qd;
            if (c > 1e-9 && 1 / c <= 2 * kMiterLimit) {
                double k = h / c / ml;
                Pt mpt{v.x + (int64_t)(mx * k), v.y + (int64_t)(my * k)};
                qd = {{v, a, mpt, b}, 4};
            } else {
                qd = {{v, a, b, v}, 3};
            }
            sh.joins.push_back(qd);
        }
    }
}

bool inside(const Shape& sh, int64_t x, int64_t y, double hw)
{
    if (sh.fill) {
        int wind = 0;
        for (const Sub& s : sh.subs)
            wind += winding(s.p.data(), s.p.size(), x, y);
        return wind != 0;
    }
    double h = hw * (1 << kQ);
    for (const Seg& s : sh.segs) {
        double px = (double)(x - s.a.x), py = (double)(y - s.a.y);
        double t = px * s.ux + py * s.uy;
        if (t < 0 || t > s.len)
            continue;
        double d = px * s.uy - py * s.ux;
        if (d <= h && d >= -h)
            return true;
    }
    for (const Quad& qd : sh.joins)
        if (winding(qd.v, (size_t)qd.n, x, y))
            return true;
    return false;
}

void store(Coverage& out, int x, int y, int v)
{
    out.rot[(size_t)(out.w - 1 - x) * out.h + y] = (uint8_t)v;
}

}

bool glyph_coverage(const char* name, int px, Coverage& out)
{
    const Def* def = nullptr;
    for (const Def& d : kGlyphs)
        if (!strcmp(d.name, name))
            def = &d;
    if (!def || px <= 0)
        return false;
    Shape sh;
    sh.fill = def->fill;
    sh.subs = parse(def->d);
    double hw = kStroke / 2.0;
    if (!sh.fill)
        stroke(sh, hw);
    out.w = out.h = px;
    out.rot.assign((size_t)px * px, 0);
    double k = (double)kBox / px;
    for (int y = 0; y < px; y++)
        for (int x = 0; x < px; x++) {
            int hit = 0;
            for (int j = 0; j < kSub; j++)
                for (int i = 0; i < kSub; i++) {
                    int64_t sx = q((x + (i + 0.5) / kSub) * k), sy = q((y + (j + 0.5) / kSub) * k);
                    hit += inside(sh, sx, sy, hw);
                }
            store(out, x, y, hit * 255 / (kSub * kSub));
        }
    return true;
}

void ring_coverage(int px, int stroke_px, Coverage& out)
{
    out.w = out.h = px;
    out.rot.assign((size_t)px * px, 0);
    int64_t n = (int64_t)px * kSub;
    int64_t ro = n * n;
    int64_t ri = (n - 2 * (int64_t)stroke_px * kSub) * (n - 2 * (int64_t)stroke_px * kSub);
    for (int y = 0; y < px; y++)
        for (int x = 0; x < px; x++) {
            int hit = 0;
            for (int j = 0; j < kSub; j++)
                for (int i = 0; i < kSub; i++) {
                    int64_t dx = 2 * ((int64_t)x * kSub + i) + 1 - n, dy = 2 * ((int64_t)y * kSub + j) + 1 - n;
                    int64_t d = dx * dx + dy * dy;
                    hit += d <= ro && d >= ri;
                }
            store(out, x, y, hit * 255 / (kSub * kSub));
        }
}

void arc_coverage(int px, int stroke_px, int start_deg, int sweep_deg, Coverage& out)
{
    ring_coverage(px, stroke_px, out);
    if (sweep_deg >= 360)
        return;
    const double rad = 3.14159265358979323846 / 180.0;
    int64_t sx = std::llround(std::cos(start_deg * rad) * 65536), sy = std::llround(std::sin(start_deg * rad) * 65536);
    int64_t ex = std::llround(std::cos((start_deg + sweep_deg) * rad) * 65536);
    int64_t ey = std::llround(std::sin((start_deg + sweep_deg) * rad) * 65536);
    for (int y = 0; y < px; y++)
        for (int x = 0; x < px; x++) {
            int64_t dx = 2 * x + 1 - px, dy = 2 * y + 1 - px;
            int64_t cs = sx * dy - sy * dx, pe = dx * ey - dy * ex;
            bool in = sweep_deg <= 180 ? cs >= 0 && pe > 0 : !(pe <= 0 && cs < 0);
            if (!in)
                store(out, x, y, 0);
        }
}

void scale_coverage(const Coverage& src, int px, Coverage& out)
{
    out.w = out.h = px;
    out.rot.assign((size_t)px * px, 0);
    if (src.w <= 0 || px <= 0)
        return;
    auto at = [&](int x, int y) -> int {
        if (x < 0 || y < 0 || x >= src.w || y >= src.h)
            return 0;
        return src.rot[(size_t)(src.w - 1 - x) * src.h + y];
    };
    int64_t step = ((int64_t)src.w << 16) / px;
    for (int y = 0; y < px; y++) {
        int64_t sy = (((int64_t)y << 16) + (1 << 15)) * src.h / px - (1 << 15);
        int y0 = (int)(sy >> 16);
        int fy = (int)(sy & 0xFFFF);
        if (sy < 0) {
            y0 = -1;
            fy = (int)(sy + 65536);
        }
        for (int x = 0; x < px; x++) {
            int64_t sx = ((int64_t)x * step) + (step >> 1) - (1 << 15);
            int x0 = (int)(sx >> 16);
            int fx = (int)(sx & 0xFFFF);
            if (sx < 0) {
                x0 = -1;
                fx = (int)(sx + 65536);
            }
            int64_t top = (int64_t)at(x0, y0) * (65536 - fx) + (int64_t)at(x0 + 1, y0) * fx;
            int64_t bot = (int64_t)at(x0, y0 + 1) * (65536 - fx) + (int64_t)at(x0 + 1, y0 + 1) * fx;
            store(out, x, y, (int)((top * (65536 - fy) + bot * fy) >> 32));
        }
    }
}

const Coverage& GlyphCache::arc(int px, int stroke_px, int start_deg, int sweep_deg)
{
    std::string k = "arc:" + std::to_string(px) + ":" + std::to_string(stroke_px) + ":" + std::to_string(start_deg) + ":" +
                    std::to_string(sweep_deg);
    auto it = map_.find(k);
    if (it != map_.end())
        return it->second;
    Coverage& cv = map_[k];
    arc_coverage(px, stroke_px, start_deg, sweep_deg, cv);
    return cv;
}

const Coverage& GlyphCache::glyph(const char* name, int px)
{
    std::string k = std::string(name) + ":" + std::to_string(px);
    auto it = map_.find(k);
    if (it != map_.end())
        return it->second;
    Coverage& cv = map_[k];
    glyph_coverage(name, px, cv);
    return cv;
}

const Coverage& GlyphCache::ring(int px, int stroke_px)
{
    std::string k = "ring:" + std::to_string(px) + ":" + std::to_string(stroke_px);
    auto it = map_.find(k);
    if (it != map_.end())
        return it->second;
    Coverage& cv = map_[k];
    ring_coverage(px, stroke_px, cv);
    return cv;
}

void draw_centered(Canvas& c, const Coverage& cv, int cx, int cy, uint32_t rgb, int a)
{
    if (cv.w > 0)
        c.coverage(cv.rot.data(), cv.w, cv.h, cx - cv.w / 2, cy - cv.h / 2, rgb, a);
}

}
