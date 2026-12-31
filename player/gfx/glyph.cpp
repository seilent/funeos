#include "glyph.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <type_traits>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace fd {

namespace {

constexpr int kBox = 32;
constexpr int kStroke = 4;
constexpr int kSub = 4;
constexpr int kQ = 16;
constexpr double kMiterLimit = 2.0;
constexpr int kBoxDivMax = 31;

std::atomic<uint32_t> div_passes{0};

struct CoverScratch {
    std::vector<uint8_t> a, b, line;
};
CoverScratch cover_scratch;

const GlyphPath kGlyphs[] = {
    {"back", false, "M 28 16 L 5 16 M 14 7 L 5 16 L 14 25"},
    {"play", true, "M 9 5 L 27 16 L 9 27 Z"},
    {"pause", true, "M 7 5 H 13 V 27 H 7 Z M 19 5 H 25 V 27 H 19 Z"},
    {"seekForward", true, "M 0.7 6.65 L 16 16 L 0.7 25.35 Z M 16 6.65 L 31.3 16 L 16 25.35 Z"},
    {"seekBack", true, "M 31.3 6.65 L 16 16 L 31.3 25.35 Z M 16 6.65 L 0.7 16 L 16 25.35 Z"},
    {"pauseWide", true, "M 6.43 5 H 12.43 V 27 H 6.43 Z M 19.57 5 H 25.57 V 27 H 19.57 Z"},
    {"next", true, "M 5 5 L 21 16 L 5 27 Z M 23 5 H 27 V 27 H 23 Z"},
    {"previous", true, "M 27 5 L 11 16 L 27 27 Z M 5 5 H 9 V 27 H 5 Z"},
    {"skipNext", true, "M 1.7 8 L 13.8 16 L 1.7 24 Z M 13.8 8 L 25.9 16 L 13.8 24 Z M 27.35 8 H 30.3 V 24 H 27.35 Z"},
    {"skipPrevious", true, "M 30.3 8 L 18.2 16 L 30.3 24 Z M 18.2 8 L 6.1 16 L 18.2 24 Z M 4.65 8 H 1.7 V 24 H 4.65 Z"},
    {"shuffle", false, "M 4 9 H 10 L 22 23 H 28 M 4 23 H 10 L 22 9 H 28 M 24 5 L 28 9 L 24 13 M 24 19 L 28 23 L 24 27"},
    {"repeat", false, "M 13.92 4.18 A 12 12 0 1 0 22 5.61 M 5.41 2.45 L 13.92 4.18 L 11.76 10.58"},
    {"one", false, "M 18.2 10.19 V 22.24 M 15.1 12.24 L 16.3 11.39 M 14.2 20.24 H 22.2"},
    {"heart", true, "M 16 28 L 5.5 17 A 7 7 0 0 1 16 9 A 7 7 0 0 1 26.5 17 Z"},
    {"heartOpen", false, "M 16 26 L 6.95 16.5 A 5 5 0 0 1 16 10.6 A 5 5 0 0 1 25.05 16.5 Z"},
    {"heartIn", true, "M 16 26 L 6.95 16.5 A 5 5 0 0 1 16 10.6 A 5 5 0 0 1 25.05 16.5 Z"},
    {"heartBroken", true,
     "M 14.5 26.43 L 5.5 17 A 7 7 0 0 1 14.4 8.22 L 12.4 13.4 L 16 17.4 L 13 21.6 Z "
     "M 17.5 26.43 L 16.2 21.6 L 19.2 17.4 L 15.6 13.4 L 17.6 8.22 A 7 7 0 0 1 26.5 17 Z"},
    {"queueNext", true, "M 2 2 L 13 8.5 L 2 15 Z"},
    {"queueNextList", false, "M 17 8.5 H 30 M 2 19.5 H 30 M 2 27.5 H 30"},
    {"queueAdd", false, "M 2 4.5 H 30 M 2 12.5 H 30 M 2 23.5 H 14 M 24 17 V 30 M 17.5 23.5 H 30.5"},
    {"up", false, "M 16 28 V 5 M 7 14 L 16 5 L 25 14"},
    {"down", false, "M 16 4 V 27 M 7 18 L 16 27 L 25 18"},
    {"more", true, "M 3 13.5 H 8 V 18.5 H 3 Z M 13.5 13.5 H 18.5 V 18.5 H 13.5 Z M 24 13.5 H 29 V 18.5 H 24 Z"},
    {"plus", false, "M 16 4 V 28 M 4 16 H 28"},
    {"minus", false, "M 4 16 H 28"},
    {"bluetooth", false, "M 8 10 L 24 22 L 16 29 V 3 L 24 10 L 8 22"},
    {"phone", true,
     "M 12.5 5 H 19.5 A 2 2 0 0 1 21.5 7 V 25 A 2 2 0 0 1 19.5 27 H 12.5 A 2 2 0 0 1 10.5 25 V 7 A 2 2 0 0 1 12.5 5 Z"},
    {"battery", false, "M 3 9 H 25 V 23 H 3 Z M 27 13 V 19"},
    {"bolt", true, "M 19 3 L 7 18 H 15 L 13 29 L 25 14 H 17 Z"},
    {"plug", true, "M 9 3 H 12.5 V 10 H 19.5 V 3 H 23 V 10 H 26 V 17 L 21 23 H 18 V 29 H 14 V 23 H 11 L 6 17 V 10 H 9 Z"},
    {"wifiDot", true, "M 28 28 H 21 A 7 7 0 0 1 28 21 Z"},
    {"wifiArc1", false, "M 14 28 A 14 14 0 0 1 28 14"},
    {"wifiArc2", false, "M 6 28 A 22 22 0 0 1 28 6"},
    {"speaker", true, "M 2 12 H 7 L 14 5 V 27 L 7 20 H 2 Z"},
    {"speakerWaves", false, "M 18.8 12.4 A 6 6 0 0 1 18.8 19.6 M 25.2 7.6 A 14 14 0 0 1 25.2 24.4"},
    {"micHead", true, "M 12.5 6.5 A 3.5 3.5 0 0 1 19.5 6.5 V 10.5 A 3.5 3.5 0 0 1 12.5 10.5 Z"},
    {"micBase", false, "M 6.5 8.5 V 10.5 A 9.5 9.5 0 0 0 25.5 10.5 V 8.5 M 16 20 V 27 M 9 27 H 23"},
    {"searchRing", false, "M 13 12 A 7 7 0 1 1 27 12 A 7 7 0 1 1 13 12 Z"},
    {"searchHandle", false, "M 13.8 18.2 L 4.5 27.5"},
    {"home", false, "M 5 27 V 16.83 L 16 5.83 L 27 16.83 V 27 Z"},
    {"disc", true,
     "M 16 3 A 13 13 0 0 1 16 29 A 13 13 0 0 1 16 3 Z M 16 7 A 9 9 0 0 0 16 25 A 9 9 0 0 0 16 7 Z "
     "M 16 11 A 5 5 0 0 1 16 21 A 5 5 0 0 1 16 11 Z"},
    {"gear", true,
     "M 13.34 7.4 L 13.34 3 L 18.66 3 L 18.66 7.4 A 9 9 0 0 1 22.12 9.4 L 25.93 7.2 L 28.59 11.8 L 24.77 14 "
     "A 9 9 0 0 1 24.77 18 L 28.59 20.2 L 25.93 24.8 L 22.12 22.6 A 9 9 0 0 1 18.66 24.6 L 18.66 29 L 13.34 29 "
     "L 13.34 24.6 A 9 9 0 0 1 9.88 22.6 L 6.07 24.8 L 3.41 20.2 L 7.23 18 A 9 9 0 0 1 7.23 14 L 3.41 11.8 "
     "L 6.07 7.2 L 9.88 9.4 A 9 9 0 0 1 13.34 7.4 Z M 16 11 A 5 5 0 0 0 16 21 A 5 5 0 0 0 16 11 Z"},
    {"check", false, "M 4.415 15.294 L 12.138 23.017 L 27.585 7.570"},
    {"cross", false, "M 4.415 4.415 L 27.585 27.585 M 27.585 4.415 L 4.415 27.585"},
    {"airplane", true,
     "M 14 5 A 2 2 0 0 1 18 5 V 12 L 29 19 V 22 L 18 18.5 V 25 L 21.5 27.5 V 29.5 L 16 28 L 10.5 29.5 V 27.5 L 14 25 "
     "V 18.5 L 3 22 V 19 L 14 12 Z"},
    {"moon", true, "M 19 4 A 12 12 0 1 0 28 20 A 11 11 0 0 1 19 4 Z"},
    {"sliders", false, "M 7 4 V 28 M 16 4 V 28 M 25 4 V 28 M 3 19 H 11 M 12 10 H 20 M 21 22 H 29"},
    {"lock", false, "M 7 14 H 25 V 27 H 7 Z M 11 14 V 10 A 5 5 0 0 1 21 10 V 14"},
    {"phones", false, "M 5 21 V 16 A 11 11 0 0 1 27 16 V 21 M 5 19 H 9 V 27 H 5 Z M 23 19 H 27 V 27 H 23 Z"},
    {"person", false,
     "M 11.5 8.5 A 4.5 4.5 0 1 1 20.5 8.5 A 4.5 4.5 0 1 1 11.5 8.5 Z M 6.25 29.25 A 9.75 9.75 0 0 1 25.75 29.25"},
    {"album", true,
     "M 3 3 H 29 V 29 H 3 Z M 7 7 V 25 H 25 V 7 Z "
     "M 16 9.5 A 6.5 6.5 0 0 1 16 22.5 A 6.5 6.5 0 0 1 16 9.5 Z "
     "M 16 13.75 A 2.25 2.25 0 0 0 16 18.25 A 2.25 2.25 0 0 0 16 13.75 Z"},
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
        if (c != 'M' && out.empty()) {
            out.push_back({});
            out.back().p.push_back({q(x), q(y)});
        }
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

int64_t cross(const Pt& a, const Pt& b, int64_t x, int64_t y)
{
    return (b.x - a.x) * (y - a.y) - (x - a.x) * (b.y - a.y);
}

int crossing(const Pt& a, const Pt& b, int64_t x, int64_t y)
{
    if (a.y <= y)
        return b.y > y && cross(a, b, x, y) > 0 ? 1 : 0;
    return b.y <= y && cross(a, b, x, y) < 0 ? -1 : 0;
}

int winding(const Pt* v, size_t n, int64_t x, int64_t y)
{
    int wind = 0;
    for (size_t i = 0; i < n; i++)
        wind += crossing(v[i], v[(i + 1) % n], x, y);
    return wind;
}

struct Seg {
    Pt a, b;
    double ux, uy, len;
};

struct Edge {
    Pt a, b;
};

struct Box {
    int64_t x0, y0, x1, y1;
};

Box box_of(const Pt* v, size_t n, int64_t m)
{
    Box b{v[0].x, v[0].y, v[0].x, v[0].y};
    for (size_t i = 1; i < n; i++) {
        b.x0 = std::min(b.x0, v[i].x);
        b.y0 = std::min(b.y0, v[i].y);
        b.x1 = std::max(b.x1, v[i].x);
        b.y1 = std::max(b.y1, v[i].y);
    }
    return {b.x0 - m, b.y0 - m, b.x1 + m, b.y1 + m};
}

struct Shape {
    bool fill;
    std::vector<Sub> subs;
    std::vector<Seg> segs;
    std::vector<Quad> joins;
    std::vector<Edge> edges;
    std::vector<Box> edge_box, seg_box, join_box;
};

struct Near {
    std::vector<int> edges, segs, joins;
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

void boxes(Shape& sh, double hw)
{
    if (sh.fill)
        for (const Sub& s : sh.subs)
            for (size_t i = 0; i < s.p.size(); i++) {
                Pt v[2] = {s.p[i], s.p[(i + 1) % s.p.size()]};
                sh.edges.push_back({v[0], v[1]});
                sh.edge_box.push_back(box_of(v, 2, 0));
            }
    int64_t m = (int64_t)std::ceil(hw * (1 << kQ)) + 2;
    for (const Seg& s : sh.segs) {
        Pt v[2] = {s.a, s.b};
        sh.seg_box.push_back(box_of(v, 2, m));
    }
    for (const Quad& qd : sh.joins)
        sh.join_box.push_back(box_of(qd.v, (size_t)qd.n, 0));
}

void near_row(const Shape& sh, int64_t y0, int64_t y1, Near& n)
{
    n.edges.clear();
    n.segs.clear();
    n.joins.clear();
    for (size_t i = 0; i < sh.edge_box.size(); i++)
        if (sh.edge_box[i].y0 <= y1 && sh.edge_box[i].y1 >= y0)
            n.edges.push_back((int)i);
    for (size_t i = 0; i < sh.seg_box.size(); i++)
        if (sh.seg_box[i].y0 <= y1 && y0 <= sh.seg_box[i].y1)
            n.segs.push_back((int)i);
    for (size_t i = 0; i < sh.join_box.size(); i++)
        if (sh.join_box[i].y0 <= y1 && y0 <= sh.join_box[i].y1)
            n.joins.push_back((int)i);
}

void near(const Shape& sh, const Near& row, int64_t x0, int64_t x1, Near& n)
{
    n.edges.clear();
    n.segs.clear();
    n.joins.clear();
    for (int i : row.edges)
        if (sh.edge_box[i].x1 >= x0)
            n.edges.push_back(i);
    for (int i : row.segs)
        if (sh.seg_box[i].x0 <= x1 && x0 <= sh.seg_box[i].x1)
            n.segs.push_back(i);
    for (int i : row.joins)
        if (sh.join_box[i].x0 <= x1 && x0 <= sh.join_box[i].x1)
            n.joins.push_back(i);
}

bool inside(const Shape& sh, const Near& n, int64_t x, int64_t y, double hw)
{
    if (sh.fill) {
        int wind = 0;
        for (int i : n.edges)
            wind += crossing(sh.edges[i].a, sh.edges[i].b, x, y);
        return wind != 0;
    }
    double h = hw * (1 << kQ);
    for (int i : n.segs) {
        const Seg& s = sh.segs[i];
        double px = (double)(x - s.a.x), py = (double)(y - s.a.y);
        double t = px * s.ux + py * s.uy;
        if (t < 0 || t > s.len)
            continue;
        double d = px * s.uy - py * s.ux;
        if (d <= h && d >= -h)
            return true;
    }
    for (int i : n.joins)
        if (winding(sh.joins[i].v, (size_t)sh.joins[i].n, x, y))
            return true;
    return false;
}

void store(Coverage& out, int x, int y, int v)
{
    out.rot[out.index(x, y)] = (uint8_t)v;
}

Shape make_shape(const char* d, bool fill)
{
    Shape sh;
    sh.fill = fill;
    sh.subs = parse(d);
    double hw = kStroke / 2.0;
    if (!sh.fill)
        stroke(sh, hw);
    boxes(sh, hw);
    return sh;
}

const Shape& glyph_shape(ptrdiff_t i)
{
    static const std::vector<Shape> shapes = [] {
        std::vector<Shape> v;
        for (const GlyphPath& d : kGlyphs)
            v.push_back(make_shape(d.d, d.fill));
        return v;
    }();
    return shapes[i];
}

bool cover(const Shape& sh, int px, Coverage& out, fx scale)
{
    if (px <= 0)
        return false;
    double hw = kStroke / 2.0;
    out.w = out.h = px;
    out.rot.assign((size_t)px * px, 0);
    double size = px * (scale / 65536.0), k = kBox / size, off = (px - size) / 2;
    std::vector<int64_t> lo((size_t)px), hi((size_t)px), at((size_t)px * kSub);
    for (int v = 0; v < px; v++) {
        lo[v] = q((v + 0.5 / kSub - off) * k);
        hi[v] = q((v + (kSub - 0.5) / kSub - off) * k);
        for (int i = 0; i < kSub; i++)
            at[v * kSub + i] = q((v + (i + 0.5) / kSub - off) * k);
    }
    Near row, n;
    for (int y = 0; y < px; y++) {
        near_row(sh, lo[y], hi[y], row);
        if (row.edges.empty() && row.segs.empty() && row.joins.empty())
            continue;
        const int64_t* sy = &at[y * kSub];
        for (int x = 0; x < px; x++) {
            near(sh, row, lo[x], hi[x], n);
            if (n.edges.empty() && n.segs.empty() && n.joins.empty())
                continue;
            const int64_t* sx = &at[x * kSub];
            int hit = 0;
            for (int j = 0; j < kSub; j++)
                for (int i = 0; i < kSub; i++)
                    hit += inside(sh, n, sx[i], sy[j], hw);
            store(out, x, y, hit * 255 / (kSub * kSub));
        }
    }
    return true;
}

}

const GlyphPath* glyph_path(size_t i) { return i < sizeof(kGlyphs) / sizeof(kGlyphs[0]) ? &kGlyphs[i] : nullptr; }

bool glyph_coverage(const char* name, int px, Coverage& out, fx scale)
{
    for (const GlyphPath& d : kGlyphs)
        if (!strcmp(d.name, name))
            return cover(glyph_shape(&d - kGlyphs), px, out, scale);
    return false;
}

bool path_coverage(const char* d, bool fill, int px, Coverage& out, fx scale)
{
    return px > 0 && cover(make_shape(d, fill), px, out, scale);
}

void ring_coverage(int px, int stroke_px, Coverage& out, fx scale)
{
    out.w = out.h = px;
    out.rot.assign((size_t)px * px, 0);
    int64_t n = (int64_t)px * kSub;
    int64_t o = n * scale, in = (n - 2 * (int64_t)stroke_px * kSub) * scale;
    int64_t ro = o * o, ri = in * in;
    size_t m = px > 0 ? (size_t)px : 0;
    std::vector<int64_t> lo(m), hi(m), sq(m * kSub);
    for (int v = 0; v < px; v++) {
        int64_t a = 2 * (int64_t)v * kSub + 1 - n, b = a + 2 * (kSub - 1);
        int64_t l = a > 0 ? a : b < 0 ? -b : 0, h = std::max(std::abs(a), std::abs(b));
        lo[v] = (l * l) << (2 * kFxBits);
        hi[v] = (h * h) << (2 * kFxBits);
    }
    for (size_t s = 0; s < sq.size(); s++) {
        int64_t d = 2 * (int64_t)s + 1 - n;
        sq[s] = (d * d) << (2 * kFxBits);
    }
    for (int y = 0; y < px; y++) {
        const int64_t* sy = &sq[y * kSub];
        for (int x = 0; x < px; x++) {
            int64_t l = lo[x] + lo[y], h = hi[x] + hi[y];
            if (l > ro || h < ri)
                continue;
            if (h <= ro && l >= ri) {
                store(out, x, y, 255);
                continue;
            }
            const int64_t* sx = &sq[x * kSub];
            int hit = 0;
            for (int j = 0; j < kSub; j++)
                for (int i = 0; i < kSub; i++) {
                    int64_t d = sx[i] + sy[j];
                    hit += d <= ro && d >= ri;
                }
            store(out, x, y, hit * 255 / (kSub * kSub));
        }
    }
}

void arc_coverage(int px, int stroke_px, int start_deg, int sweep_deg, Coverage& out, fx scale)
{
    ring_coverage(px, stroke_px, out, scale);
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

BoxDiv box_div(int n)
{
    if (n < 1 || n > kBoxDivMax)
        return {};
    int s = 13;
    while ((1 << (s - 13)) < n)
        s++;
    return {(uint32_t)(((1u << s) + (uint32_t)n - 1) / (uint32_t)n), s};
}

uint32_t box_div_passes() { return div_passes.load(std::memory_order_relaxed); }

void reserve_cover_scratch(size_t n, size_t line)
{
    cover_scratch.a.assign(n, 0);
    cover_scratch.b.assign(n, 0);
    cover_scratch.line.assign(line, 0);
    cover_scratch.a.clear();
    cover_scratch.b.clear();
    cover_scratch.line.clear();
}

namespace {

static_assert(std::is_same_v<LiveL, Rows>, "the box and dilate passes walk a coverage row by row");

#if !defined(__mips__)
using Bytes = uint8_t __attribute__((vector_size(16)));
using Half = uint8_t __attribute__((vector_size(8)));
using Sums = uint16_t __attribute__((vector_size(16)));
constexpr int kSums = 8, kBytes = 16;

template <class V, class T> inline V load(const T* p)
{
    V v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

template <class V, class T> inline void save(T* p, V v) { std::memcpy(p, &v, sizeof v); }

inline Sums wide(const uint8_t* p) { return __builtin_convertvector(load<Half>(p), Sums); }

inline Sums mul_high(Sums v, uint16_t m)
{
#if defined(__aarch64__)
    uint16x8_t u = (uint16x8_t)v;
    uint32x4_t lo = vmull_n_u16(vget_low_u16(u), m), hi = vmull_high_n_u16(u, m);
    return (Sums)vuzp2q_u16(vreinterpretq_u16_u32(lo), vreinterpretq_u16_u32(hi));
#else
    for (int i = 0; i < kSums; i++)
        v[i] = (uint16_t)((uint32_t)v[i] * m >> 16);
    return v;
#endif
}
#endif

struct MulQuot {
    uint32_t m;
    int s;

    uint32_t one(uint32_t v) const { return v * m >> s; }
#if !defined(__mips__)
    Sums eight(Sums v) const
    {
        return s > 16 ? mul_high(v, (uint16_t)m) >> (s - 16) : mul_high(v, (uint16_t)(m << (16 - s)));
    }
#endif
};

struct DivQuot {
    uint32_t n;

    uint32_t one(uint32_t v) const { return v / n; }
#if !defined(__mips__)
    Sums eight(Sums v) const { return v / (uint16_t)n; }
#endif
};

#if !defined(__mips__)
template <class Quot> void box_line(const uint8_t* s, uint8_t* d, int r, int w, uint16_t* at, Quot quot)
{
    std::fill_n(at, r + 1, 0);
    uint16_t sum = 0, half = (uint16_t)r, *p = at + r + 1;
    for (int x = 0; x < w; x++)
        p[x] = sum = (uint16_t)(sum + s[x]);
    std::fill_n(p + w, r, sum);
    const uint16_t* to = p + r;
    int x = 0;
    for (; x + kSums <= w; x += kSums)
        save(d + x, __builtin_convertvector(quot.eight(load<Sums>(to + x) - load<Sums>(at + x) + half), Half));
    for (; x < w; x++)
        d[x] = (uint8_t)quot.one((uint32_t)(uint16_t)(to[x] - at[x]) + half);
}
#else
template <class Quot> void box_line(const uint8_t* s, uint8_t* d, int r, int w, uint16_t*, Quot quot)
{
    uint32_t sum = (uint32_t)r;
    for (int x = 0; x < std::min(r, w); x++)
        sum += s[x];
    int in = std::max(w - r, 0), out = std::min(r + 1, w), a = std::min(in, out), b = std::max(in, out), x = 0;
    for (; x < a; x++)
        d[x] = (uint8_t)quot.one(sum += s[x + r]);
    if (in > out)
        for (; x < b; x++) {
            sum += (uint32_t)s[x + r] - s[x - r - 1];
            d[x] = (uint8_t)quot.one(sum);
        }
    else
        for (; x < b; x++)
            d[x] = (uint8_t)quot.one(sum);
    for (; x < w; x++)
        d[x] = (uint8_t)quot.one(sum -= s[x - r - 1]);
}
#endif

template <class Quot>
void box_row(const uint8_t* in, const uint8_t* out, uint16_t* sums, uint8_t* d, int r, int w, Quot quot)
{
    uint16_t half = (uint16_t)r;
    int x = 0;
#if !defined(__mips__)
    for (; x + kSums <= w; x += kSums) {
        Sums v = load<Sums>(sums + x) + wide(in + x) - wide(out + x);
        save(sums + x, v);
        save(d + x, __builtin_convertvector(quot.eight(v + half), Half));
    }
#endif
    for (; x < w; x++) {
        uint32_t v = (uint32_t)sums[x] + in[x] - out[x];
        sums[x] = (uint16_t)v;
        d[x] = (uint8_t)quot.one(v + half);
    }
}

void max_row(uint8_t* d, const uint8_t* a, const uint8_t* b, int w)
{
    int x = 0;
#if !defined(__mips__)
    for (; x + kBytes <= w; x += kBytes) {
        Bytes u = load<Bytes>(a + x), v = load<Bytes>(b + x);
        save(d + x, u > v ? u : v);
    }
#endif
    for (; x < w; x++)
        d[x] = std::max(a[x], b[x]);
}

}

void GlowBands::begin(const Coverage& src, int grow, Coverage& out, int hole, int reach)
{
    src_ = &src;
    out_ = &out;
    grow_ = grow;
    hole_ = hole;
    reach_ = reach;
    w_ = src.w + 2 * grow;
    h_ = src.h + 2 * grow;
    at_ = 0;
    out.w = w_;
    out.h = h_;
    out.rot.assign((size_t)std::max(0, w_) * std::max(0, h_), 0);
    stage_ = 8;
    if (src.w <= 0 || grow <= 0)
        return;
    a_.assign((size_t)w_ * h_, 0);
    b_.assign((size_t)w_ * h_, 0);
    int r = reach > 0 ? (reach + 2) / 3 : std::max(1, grow / 3);
    line_.resize((size_t)std::max(2 * (w_ + 2 * r + 1), 3 * w_));
    stage_ = 0;
}

void GlowBands::enter(int s)
{
    for (; s >= 1 && s <= 6; s++) {
        int k = (s - 1) / 2;
        r_ = reach_ > 0 ? (reach_ + 2 - k) / 3 : std::max(1, grow_ / 3);
        if (r_ > 0) {
            n_ = 2 * r_ + 1;
            q_ = box_div(n_);
            break;
        }
    }
    stage_ = s;
    at_ = 0;
}

bool GlowBands::step()
{
    int w = w_, h = h_;
    if (stage_ == 0) {
        if (at_ < src_->h)
            std::copy_n(src_->rot.data() + src_->index(0, at_), src_->w, a_.data() + (size_t)(at_ + grow_) * w + grow_);
        if (++at_ >= src_->h)
            enter(1);
    } else if (stage_ <= 6) {
        bool col = (stage_ - 1) & 1;
        const uint8_t* in = col ? b_.data() : a_.data();
        uint8_t* to = (col ? a_.data() : b_.data()) + (size_t)at_ * w;
        uint16_t* sums = reinterpret_cast<uint16_t*>(line_.data());
        const uint8_t* none = line_.data() + 2 * (size_t)w;
        auto row = [&](int y) { return y >= 0 && y < h ? in + (size_t)y * w : none; };
        if (col && at_ == 0) {
            std::fill_n(line_.data(), 3 * (size_t)w, 0);
            for (int y = 0; y < std::min(r_, h); y++) {
                const uint8_t* s = row(y);
                for (int x = 0; x < w; x++)
                    sums[x] = (uint16_t)(sums[x] + s[x]);
            }
        }
        auto pass = [&](auto quot) {
            if (col)
                box_row(row(at_ + r_), row(at_ - r_ - 1), sums, to, r_, w, quot);
            else
                box_line(row(at_), to, r_, w, sums, quot);
        };
        if (q_.m)
            pass(MulQuot{q_.m, q_.s});
        else
            pass(DivQuot{(uint32_t)n_});
        if (++at_ >= h) {
            if (q_.m)
                div_passes.fetch_add(1, std::memory_order_relaxed);
            enter(stage_ + 1);
        }
    } else if (stage_ == 7) {
        int64_t cut = (int64_t)4 * hole_ * hole_;
        int y = at_;
        uint8_t* d = out_->rot.data() + out_->index(0, y);
        std::copy_n(a_.data() + (size_t)y * w, w, d);
        for (int x = 0; hole_ > 0 && x < w; x++) {
            int64_t dx = 2 * x + 1 - w, dy = 2 * y + 1 - h;
            if (dx * dx + dy * dy < cut)
                d[x] = 0;
        }
        if (++at_ >= h)
            stage_ = 8;
    }
    return stage_ == 8;
}

void glow_coverage(const Coverage& src, int grow, Coverage& out, int hole, int reach)
{
    GlowBands bands(cover_scratch.a, cover_scratch.b, cover_scratch.line);
    bands.begin(src, grow, out, hole, reach);
    while (!bands.step()) {
    }
}

void DilateBands::begin(const Coverage& src, int r, Coverage& out)
{
    out = src;
    src_ = &src;
    out_ = &out;
    r_ = r;
    stage_ = 4;
    at_ = 0;
    if (src.w <= 0 || src.h <= 0 || r <= 0)
        return;
    w_ = src.w;
    h_ = src.h;
    k_ = 2 * r + 1;
    lw_ = w_ + 2 * r;
    lh_ = h_ + 2 * r;
    a_.assign((size_t)w_ * h_, 0);
    b_.assign((size_t)w_ * h_, 0);
    line_.assign((size_t)lw_, 0);
    stage_ = 0;
}

bool DilateBands::step()
{
    int r = r_, w = w_, h = h_, k = k_, lw = lw_, lh = lh_;
    std::vector<uint8_t> &a = a_, &b = b_;
    uint8_t* p = line_.data();
    auto take = [&](int j) {
        int y = j - r;
        if (y >= 0 && y < h)
            max_row(p, p, &b[(size_t)y * w], w);
    };
    switch (stage_) {
    case 0: {
        int y = at_;
        std::copy_n(src_->rot.data() + src_->index(0, y), w, &a[(size_t)y * w]);
        if (++at_ >= h) {
            stage_ = 1;
            at_ = 0;
        }
        break;
    }
    case 1: {
        int y = at_;
        uint8_t* d = &b[(size_t)y * w];
        std::copy_n(&a[(size_t)y * w], w, p + r);
#if !defined(__mips__)
        std::fill_n(p, r, 0);
        std::fill_n(p + r + w, r, 0);
        int span = 1;
        for (; 2 * span <= k; span *= 2)
            max_row(p, p, p + span, lw - 2 * span + 1);
        max_row(d, p, p + k - span, w);
#else
        for (int b0 = (w - 1) / k * k; b0 >= 0; b0 -= k) {
            uint8_t m = 0;
            for (int j = std::min(lw, b0 + k) - 1; j >= b0; j--) {
                m = std::max(m, p[j]);
                if (j < w)
                    d[j] = m;
            }
        }
        for (int b0 = 0; b0 < lw; b0 += k) {
            uint8_t m = 0;
            for (int j = b0; j < std::min(lw, b0 + k); j++) {
                m = std::max(m, p[j]);
                if (j >= 2 * r)
                    d[j - 2 * r] = std::max(d[j - 2 * r], m);
            }
        }
#endif
        if (++at_ >= h) {
            stage_ = 2;
            at_ = (h - 1) / k * k;
        }
        break;
    }
    case 2: {
        std::fill_n(p, w, 0);
        for (int j = std::min(lh, at_ + k) - 1; j >= at_; j--) {
            take(j);
            if (j < h)
                std::copy_n(p, w, &a[(size_t)j * w]);
        }
        at_ -= k;
        if (at_ < 0) {
            stage_ = 3;
            at_ = 0;
        }
        break;
    }
    case 3: {
        std::fill_n(p, w, 0);
        for (int j = at_; j < std::min(lh, at_ + k); j++) {
            take(j);
            if (j < 2 * r)
                continue;
            max_row(out_->rot.data() + out_->index(0, j - 2 * r), &a[(size_t)(j - 2 * r) * w], p, w);
        }
        at_ += k;
        if (at_ >= lh)
            stage_ = 4;
        break;
    }
    }
    return stage_ == 4;
}

void dilate_coverage(const Coverage& src, int r, Coverage& out)
{
    DilateBands bands(cover_scratch.a, cover_scratch.b, cover_scratch.line);
    bands.begin(src, r, out);
    while (!bands.step()) {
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
        return src.rot[src.index(x, y)];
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

void expand_coverage_rows(const Coverage& src, int w, int h, Coverage& out, int y0, int y1)
{
    if (y0 == 0) {
        out.w = w;
        out.h = h;
        out.rot.resize((size_t)w * h);
    }
    const uint8_t* s = src.rot.data();
    uint8_t* d = out.rot.data();
    int sw = src.w, sh = src.h, dx = w - sw, dy = h - sh;
    auto from = [](int v, int n, int grow) { return v < n / 2 ? v : v < n / 2 + grow ? n / 2 : v - grow; };
    for (int y = y0; y < y1; y++) {
        int sy = from(y, sh, dy);
        for (int x = 0; x < w; x++)
            d[LiveL::index(w, h, x, y)] = s[LiveL::index(sw, sh, from(x, sw, dx), sy)];
    }
}

void expand_coverage(const Coverage& src, int w, int h, Coverage& out)
{
    expand_coverage_rows(src, w, h, out, 0, h);
}

const Coverage& GlyphCache::arc(int px, int stroke_px, int start_deg, int sweep_deg, fx scale)
{
    std::string k = "arc:" + std::to_string(px) + ":" + std::to_string(stroke_px) + ":" + std::to_string(start_deg) + ":" +
                    std::to_string(sweep_deg);
    if (scale != kOne)
        k += ":s" + std::to_string(scale);
    auto it = map_.find(k);
    if (it != map_.end())
        return it->second;
    Coverage& cv = map_[k];
    arc_coverage(px, stroke_px, start_deg, sweep_deg, cv, scale);
    misses_++;
    bytes_ += cv.rot.size();
    return cv;
}

const Coverage& GlyphCache::glyph(const char* name, int px, fx scale)
{
    std::string k = std::string(name) + ":" + std::to_string(px);
    if (scale != kOne)
        k += ":s" + std::to_string(scale);
    auto it = map_.find(k);
    if (it != map_.end())
        return it->second;
    Coverage& cv = map_[k];
    glyph_coverage(name, px, cv, scale);
    misses_++;
    bytes_ += cv.rot.size();
    return cv;
}

const Coverage& GlyphCache::ring(int px, int stroke_px, fx scale)
{
    std::string k = "ring:" + std::to_string(px) + ":" + std::to_string(stroke_px);
    if (scale != kOne)
        k += ":s" + std::to_string(scale);
    auto it = map_.find(k);
    if (it != map_.end())
        return it->second;
    Coverage& cv = map_[k];
    ring_coverage(px, stroke_px, cv, scale);
    misses_++;
    bytes_ += cv.rot.size();
    return cv;
}

const Coverage& GlyphCache::halo(int px, int stroke_px, int grow, int spread)
{
    std::string k = "halo:" + std::to_string(px) + ":" + std::to_string(stroke_px) + ":" + std::to_string(grow);
    if (spread > 0)
        k += ":p" + std::to_string(spread);
    auto it = map_.find(k);
    if (it != map_.end())
        return it->second;
    const Coverage& src = ring(px + 2 * spread, stroke_px + 2 * spread);
    Coverage& cv = map_[k];
    glow_coverage(src, grow, cv, px / 2);
    misses_++;
    bytes_ += cv.rot.size();
    return cv;
}

const Coverage& GlyphCache::glow(const char* name, int px, int dilate, int grow)
{
    std::string k = "glow:" + std::string(name) + ":" + std::to_string(px) + ":" + std::to_string(dilate) + ":" +
                    std::to_string(grow);
    auto it = map_.find(k);
    if (it != map_.end())
        return it->second;
    const Coverage& src = glyph(name, px);
    Coverage pad, d;
    pad.w = src.w + 2 * dilate;
    pad.h = src.h + 2 * dilate;
    pad.rot.assign((size_t)std::max(0, pad.w) * std::max(0, pad.h), 0);
    for (int y = 0; y < src.h; y++)
        for (int x = 0; x < src.w; x++)
            pad.rot[pad.index(x + dilate, y + dilate)] = src.rot[src.index(x, y)];
    dilate_coverage(pad, dilate, d);
    Coverage& cv = map_[k];
    glow_coverage(d, grow, cv);
    misses_++;
    bytes_ += cv.rot.size();
    return cv;
}

bool GlyphCache::warm(const Icon& i)
{
    size_t m = misses_;
    if (i.glyph && i.halo)
        glow(i.glyph, i.px, i.stroke, i.halo);
    else if (i.glyph)
        glyph(i.glyph, i.px, i.scale);
    else if (i.halo)
        halo(i.px, i.stroke, i.halo, i.spread);
    else
        ring(i.px, i.stroke, i.scale);
    return misses_ != m;
}

void draw_centered(Canvas& c, const Coverage& cv, int cx, int cy, uint32_t rgb, int a)
{
    if (cv.w > 0)
        c.coverage(cv.rot.data(), cv.w, cv.h, cx - cv.w / 2, cy - cv.h / 2, rgb, a);
}

}
