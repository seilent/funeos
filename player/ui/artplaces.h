#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

#include "../gfx/canvas.h"

namespace fd {

struct ArtStrip {
    uint64_t key = 0;
    int64_t row = 0;
    uint64_t list = 0;
    int x0 = 0, x1 = 0, y = 0, h = 0;
    size_t first = 0, n = 0;
};

inline void art_strips(std::vector<InkArt>& arts, Rect clip, int view, uint64_t list, uint64_t& lone,
                       std::vector<ArtStrip>& out)
{
    out.clear();
    arts.erase(std::remove_if(arts.begin(), arts.end(),
                              [&](const InkArt& a) {
                                  return a.r.intersect(clip).empty() || a.r.x0 < clip.x0 || a.r.x1 > clip.x1;
                              }),
               arts.end());
    std::stable_sort(arts.begin(), arts.end(), [](const InkArt& a, const InkArt& b) {
        int ah = a.r.y1 - a.r.y0, bh = b.r.y1 - b.r.y0;
        return a.r.y0 != b.r.y0 ? a.r.y0 < b.r.y0 : ah != bh ? ah < bh : a.r.x0 < b.r.x0;
    });
    arts.erase(std::unique(arts.begin(), arts.end(),
                           [](const InkArt& a, const InkArt& b) { return a.img == b.img && same_rect(a.r, b.r); }),
               arts.end());
    auto mix = [](uint64_t h, uint64_t v) { return (h ^ v) * 1099511628211ull; };
    for (size_t i = 0; i < arts.size(); i++) {
        const InkArt& a = arts[i];
        int h = a.r.y1 - a.r.y0;
        if (out.empty() || out.back().y != a.r.y0 || out.back().h != h)
            out.push_back({mix(14695981039346656037ull, (uint64_t)h), (int64_t)a.r.y0 - view, list, a.r.x0, a.r.x1, a.r.y0,
                           h, i, 0});
        ArtStrip& s = out.back();
        s.key = mix(mix(s.key, a.id ? a.id : ++lone << 32), (uint64_t)(uint32_t)a.r.x0);
        s.x1 = std::max(s.x1, a.r.x1);
        s.n++;
    }
}

struct ArtPlace {
    uint64_t key = 0;
    int64_t row = 0;
    uint64_t list = 0;
    int x0 = 0, x1 = 0, h = 0, part = 0, y = 0;
    uint32_t seq = 0;
    bool drawn = false, half = false;

    int rows() const { return half ? (h + 1) / 2 : h; }
    Rect at() const
    {
        return half ? Rect{0, y, (x1 - x0 + 1) / 2, y + rows()} : Rect{x0, y, x1, y + h};
    }
};

class ArtPlaces {
public:
    void forget()
    {
        for (ArtPlace& p : v_) {
            p.key = p.list = 0;
            p.drawn = false;
        }
    }
    void begin()
    {
        for (ArtPlace& p : v_)
            p.drawn = false;
    }
    bool have(const ArtStrip& s, bool old, ArtPlace& out)
    {
        ArtPlace* at = nullptr;
        for (ArtPlace& p : v_) {
            int newer = !old || !at ? 0 : (int32_t)(p.seq - at->seq);
            if ((old ? p.list == s.list && p.row == s.row && p.h == s.h : p.key == s.key) &&
                (!at || newer > 0 || (newer == 0 && at->half)))
                at = &p;
        }
        if (!at)
            return false;
        at->drawn = true;
        at->row = s.row;
        at->list = s.list;
        out = *at;
        return true;
    }
    bool take(const ArtStrip& s, bool half, int parts, int tall, uint32_t done, ArtPlace& out)
    {
        const int h = half ? (s.h + 1) / 2 : s.h;
        auto busy = [&](const ArtPlace& p) { return p.drawn || (p.seq && (int32_t)(p.seq - done) > 0); };
        auto meets = [&](const ArtPlace& p, int k, int y) { return p.part == k && p.y < y + h && y < p.y + p.rows(); };
        int part = -1, at = 0;
        uint32_t cost = 0;
        auto weigh = [&](int k, int y) {
            uint32_t age = 0;
            if (y + h > tall)
                return;
            for (const ArtPlace& p : v_)
                if (meets(p, k, y)) {
                    if (busy(p))
                        return;
                    age = std::max(age, p.seq);
                }
            if (part < 0 || age < cost) {
                part = k;
                at = y;
                cost = age;
            }
        };
        for (int k = 0; k < parts; k++) {
            weigh(k, 0);
            for (const ArtPlace& p : v_)
                if (p.part == k) {
                    weigh(k, p.y);
                    weigh(k, p.y + p.rows());
                }
        }
        if (part < 0)
            return false;
        v_.erase(std::remove_if(v_.begin(), v_.end(), [&](const ArtPlace& p) { return meets(p, part, at); }), v_.end());
        v_.push_back({s.key, s.row, s.list, s.x0, s.x1, s.h, part, at, 0, true, half});
        out = v_.back();
        return true;
    }
    void undo() { v_.pop_back(); }
    void shown(int part, uint32_t seq)
    {
        for (ArtPlace& p : v_)
            if (p.drawn && p.part == part)
                p.seq = seq;
    }
    void drop(int part)
    {
        v_.erase(std::remove_if(v_.begin(), v_.end(), [&](const ArtPlace& p) { return p.part == part; }), v_.end());
    }

private:
    std::vector<ArtPlace> v_;
};

}
