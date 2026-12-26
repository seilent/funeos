#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace fd {

class StripPlaces {
public:
    static constexpr int kLeast = 16, kEdge = 2;
    struct Buffer {
        int w = 0, h = 0, widest = 0;
    };
    struct Place {
        int buffer = -1, x = 0, y = 0, w = 0, h = 0;
        bool turned = false;
    };

    explicit StripPlaces(std::vector<Buffer> buffers) : buffers_(std::move(buffers)), shut_(buffers_.size(), 0)
    {
        for (const Buffer& b : buffers_)
            most_ = std::max(most_, (int64_t)b.w * b.h);
    }

    static bool fits(const std::vector<Buffer>& buffers, int w, int h)
    {
        return std::any_of(buffers.begin(), buffers.end(),
                           [&](const Buffer& b) { return lies(b, w, h) || lies(b, h, w); });
    }
    int take(int w, int h, uint32_t done, bool turn = true)
    {
        sweep(done);
        Best best;
        bool giant = (int64_t)w * h * kGiant > most_;
        for (size_t j = 0; j < buffers_.size() && best.at.buffer < 0; j++)
            for (bool turned : {false, true})
                if (!turned || (turn && w != h))
                    look((int)(giant ? j : buffers_.size() - 1 - j), turned ? h : w, turned ? w : h, turned, best);
        if (best.at.buffer < 0)
            return -1;
        size_t k = 0;
        while (k < pieces_.size() && pieces_[k].taken)
            k++;
        if (k == pieces_.size())
            pieces_.emplace_back();
        pieces_[k] = Piece{best.at, 0, true, false, false};
        used_ += (size_t)w * (size_t)h;
        return (int)k;
    }
    void shown(int place, uint32_t seq)
    {
        Piece& p = pieces_[(size_t)place];
        p.seq = seq;
        p.drawn = true;
    }
    void shut(int buffer, bool on) { shut_[(size_t)buffer] = on; }
    void leave(int place) { pieces_[(size_t)place].left = true; }
    void forget(int buffer)
    {
        for (Piece& p : pieces_)
            if (p.taken && p.at.buffer == buffer) {
                used_ -= (size_t)p.at.w * (size_t)p.at.h;
                p.at.buffer = -1;
                p.drawn = false;
            }
    }
    const Place& at(int place) const { return pieces_[(size_t)place].at; }
    size_t used() const { return used_; }

private:
    static constexpr int kGiant = 8, kSmall = 12, kTurnCost = 32;
    struct Piece {
        Place at;
        uint32_t seq = 0;
        bool taken = false, left = false, drawn = false;
    };
    struct Best {
        Place at;
        int touch = -1;
    };

    static bool lies(const Buffer& b, int w, int h) { return w <= b.w && h <= b.h && w <= b.widest; }
    static int along(int a0, int a1, int b0, int b1) { return std::max(0, std::min(a1, b1) - std::max(a0, b0)); }

    int touch(int buffer, int x, int y, int w, int h) const
    {
        const Buffer& b = buffers_[(size_t)buffer];
        int sum = (x == 0 ? h : 0) + (x + w == b.w ? h : 0) + (y == 0 ? w : 0) + (y + h == b.h ? w : 0);
        for (const Piece& p : pieces_) {
            const Place& q = p.at;
            if (!p.taken || q.buffer != buffer)
                continue;
            int across = along(x, x + w, q.x, q.x + q.w), down = along(y, y + h, q.y, q.y + q.h);
            if (across && down)
                return -1;
            if (q.x + q.w == x || q.x == x + w)
                sum += down;
            if (q.y + q.h == y || q.y == y + h)
                sum += across;
        }
        return sum;
    }
    void look(int buffer, int w, int h, bool turned, Best& best)
    {
        const Buffer& b = buffers_[(size_t)buffer];
        if (shut_[(size_t)buffer] || !lies(b, w, h))
            return;
        bool far = (int64_t)w * h * kSmall < (int64_t)b.w * b.h;
        xs_.assign(1, far ? b.w - w : 0);
        ys_.assign(1, far ? b.h - h : 0);
        for (const Piece& p : pieces_)
            if (p.taken && p.at.buffer == buffer) {
                xs_.push_back(far ? p.at.x - w : p.at.x + p.at.w);
                ys_.push_back(far ? p.at.y - h : p.at.y + p.at.h);
            }
        for (int y : ys_)
            for (int x : xs_) {
                if (x < 0 || y < 0 || x + w > b.w || y + h > b.h)
                    continue;
                int t = touch(buffer, x, y, w, h);
                if (t < 0)
                    continue;
                t = (int)((int64_t)t * 1024 / (2 * (w + h))) - (turned ? kTurnCost : 0);
                if (t > best.touch || best.at.buffer < 0)
                    best = Best{Place{buffer, x, y, w, h, turned}, t};
            }
    }
    void sweep(uint32_t done)
    {
        for (Piece& p : pieces_) {
            if (!p.taken || !p.left || (p.drawn && (int32_t)(p.seq - done) > 0))
                continue;
            p.taken = false;
            if (p.at.buffer < 0)
                continue;
            used_ -= (size_t)p.at.w * (size_t)p.at.h;
        }
    }

    std::vector<Buffer> buffers_;
    std::vector<uint8_t> shut_;
    std::vector<Piece> pieces_;
    std::vector<int> xs_, ys_;
    int64_t most_ = 0;
    size_t used_ = 0;
};

}
