#include "queue.h"
#include <algorithm>

namespace fa {

PlayQueue PlayQueue::blank() const
{
    PlayQueue q(rng_);
    q.origins_ = origins_;
    q.shuffle_ = shuffle_;
    q.repeat_ = repeat_;
    q.next_key_ = next_key_;
    q.rev_ = rev_;
    q.sets_ = sets_;
    return q;
}

bool PlayQueue::operator==(const PlayQueue& o) const
{
    if (entries_.size() != o.entries_.size())
        return false;
    for (size_t i = 0; i < entries_.size(); i++) {
        const Entry &a = entries_[i], &b = o.entries_[i];
        if (a.path != b.path || a.key != b.key || !(a.span == b.span) || a.origin != b.origin)
            return false;
    }
    return order_ == o.order_ && origins_ == o.origins_ && slot_ == o.slot_ && shuffle_ == o.shuffle_ &&
           repeat_ == o.repeat_ && rng_ == o.rng_ && next_key_ == o.next_key_ && rev_ == o.rev_;
}

uint32_t PlayQueue::random(uint32_t n)
{
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 17;
    rng_ ^= rng_ << 5;
    return n ? rng_ % n : 0;
}

void PlayQueue::identity()
{
    order_.resize(entries_.size());
    for (uint32_t i = 0; i < order_.size(); i++)
        order_[i] = i;
}

void PlayQueue::shuffle_after(uint32_t first)
{
    for (uint32_t i = uint32_t(order_.size()); i > first + 1; i--)
        std::swap(order_[i - 1], order_[first + random(i - first)]);
}

uint32_t PlayQueue::slot_of(uint32_t row) const
{
    if (!shuffle_)
        return row;
    for (uint32_t s = 0; s < order_.size(); s++)
        if (order_[s] == row)
            return s;
    return 0;
}

int PlayQueue::row_of_key(uint32_t key) const
{
    for (uint32_t r = 0; r < entries_.size(); r++)
        if (entries_[r].key == key)
            return int(r);
    return -1;
}

const std::string& PlayQueue::origin(uint32_t row) const
{
    static const std::string none;
    uint16_t o = entries_[row].origin;
    return o < origins_.size() ? origins_[o] : none;
}

uint16_t PlayQueue::intern(const std::string& origin)
{
    if (origin.empty())
        return kNoOrigin;
    for (size_t i = 0; i < origins_.size(); i++)
        if (origins_[i] == origin)
            return uint16_t(i);
    if (origins_.size() >= kMaxOrigins)
        return kNoOrigin;
    origins_.push_back(origin);
    return uint16_t(origins_.size() - 1);
}

bool PlayQueue::set_origins(const std::vector<std::string>& table, const std::vector<uint16_t>& per_entry)
{
    if (table.size() > kMaxOrigins || per_entry.size() != entries_.size())
        return false;
    for (uint16_t o : per_entry)
        if (o != kNoOrigin && o >= table.size())
            return false;
    origins_ = table;
    for (size_t r = 0; r < entries_.size(); r++)
        entries_[r].origin = per_entry[r];
    return true;
}

bool PlayQueue::clear_origin(const std::string& origin)
{
    bool hit = false;
    for (std::string& o : origins_)
        if (!o.empty() && o == origin) {
            o.clear();
            hit = true;
        }
    if (hit)
        rev_++;
    return hit;
}

uint16_t PlayQueue::clear_for(size_t n, const std::string& origin)
{
    std::vector<Entry>().swap(entries_);
    std::vector<uint32_t>().swap(order_);
    entries_.reserve(n);
    order_.reserve(n);
    origins_.clear();
    sets_++;
    return intern(origin);
}

void PlayQueue::set(const std::vector<std::string>& paths, int start, bool shuffle, const std::vector<Span>& spans,
                    const std::string& origin)
{
    uint16_t o = clear_for(paths.size(), origin);
    for (size_t i = 0; i < paths.size(); i++)
        entries_.push_back(make(paths[i], spans, i, o));
    arrange(start, shuffle);
}

void PlayQueue::set(std::vector<std::string>&& paths, int start, bool shuffle, const std::vector<Span>& spans,
                    const std::string& origin)
{
    uint16_t o = clear_for(paths.size(), origin);
    for (size_t i = 0; i < paths.size(); i++)
        entries_.push_back(make(std::move(paths[i]), spans, i, o));
    std::vector<std::string>().swap(paths);
    arrange(start, shuffle);
}

uint32_t PlayQueue::set_blank(uint32_t n, int start, bool shuffle, const std::vector<Span>& spans,
                              const std::string& origin)
{
    uint16_t o = clear_for(n, origin);
    uint32_t k0 = next_key_;
    for (uint32_t i = 0; i < n; i++)
        entries_.push_back(make(std::string(), spans, i, o));
    arrange(start, shuffle);
    return k0;
}

void PlayQueue::fill_by_key(uint32_t k0, uint32_t n, std::vector<std::string>& paths, const std::vector<uint8_t>& ok)
{
    for (Entry& e : entries_) {
        uint32_t i = e.key - k0;
        if (i >= n || i >= paths.size() || !e.path.empty())
            continue;
        e.path = std::move(paths[i]);
        if (i >= ok.size() || !ok[i])
            e.span = Span{};
    }
}

void PlayQueue::arrange(int start, bool shuffle)
{
    shuffle_ = shuffle;
    identity();
    slot_ = 0;
    if (shuffle && !entries_.empty()) {
        if (start >= 0 && uint32_t(start) < entries_.size()) {
            std::swap(order_[0], order_[uint32_t(start)]);
            std::sort(order_.begin() + 1, order_.end());
            shuffle_after(1);
        } else {
            shuffle_after(0);
        }
    } else if (start > 0 && uint32_t(start) < entries_.size()) {
        slot_ = uint32_t(start);
    }
    rev_++;
}

void PlayQueue::set_shuffle(bool on)
{
    if (on == shuffle_)
        return;
    uint32_t row = current_row();
    shuffle_ = on;
    identity();
    if (on && !entries_.empty()) {
        std::swap(order_[0], order_[row]);
        std::sort(order_.begin() + 1, order_.end());
        shuffle_after(1);
        slot_ = 0;
    } else {
        slot_ = row;
    }
    rev_++;
}

bool PlayQueue::set_order(const std::vector<uint32_t>& order)
{
    if (!shuffle_ || order.size() != entries_.size())
        return false;
    std::vector<bool> seen(order.size(), false);
    for (uint32_t v : order) {
        if (v >= order.size() || seen[v])
            return false;
        seen[v] = true;
    }
    uint32_t row = current_row();
    order_ = order;
    slot_ = slot_of(row);
    rev_++;
    return true;
}

uint32_t PlayQueue::enqueue(const std::vector<std::string>& paths, const std::vector<Span>& spans,
                            const std::string& origin)
{
    if (paths.empty())
        return 0;
    bool was_empty = entries_.empty();
    uint32_t first = uint32_t(entries_.size());
    uint16_t o = intern(origin);
    entries_.reserve(entries_.size() + paths.size());
    order_.reserve(entries_.size() + paths.size());
    for (size_t i = 0; i < paths.size(); i++)
        entries_.push_back(make(paths[i], spans, i, o));
    if (!shuffle_) {
        identity();
    } else if (was_empty) {
        identity();
        slot_ = 0;
        shuffle_after(0);
    } else {
        uint32_t base = uint32_t(order_.size());
        for (uint32_t r = first; r < entries_.size(); r++)
            order_.push_back(r);
        shuffle_after(base);
        uint32_t old = base - slot_ - 1, add = uint32_t(order_.size()) - base;
        for (uint32_t w = uint32_t(order_.size()); old && add; w--) {
            if (random(old + add) < add) {
                add--;
            } else {
                std::swap(order_[w - 1], order_[slot_ + old]);
                old--;
            }
        }
    }
    rev_++;
    return uint32_t(paths.size());
}

uint32_t PlayQueue::append_block(std::vector<std::string>&& paths, const std::vector<Span>& spans,
                                 const std::string& origin)
{
    uint32_t first = uint32_t(entries_.size());
    if (paths.empty())
        return first;
    uint16_t o = intern(origin);
    entries_.reserve(entries_.size() + paths.size());
    order_.reserve(entries_.size() + paths.size());
    for (size_t i = 0; i < paths.size(); i++) {
        entries_.push_back(Entry{std::move(paths[i]), next_key_++, i < spans.size() ? spans[i] : Span{}, o});
        order_.push_back(uint32_t(entries_.size() - 1));
    }
    if (shuffle_)
        shuffle_after(first);
    rev_++;
    return first;
}

uint32_t PlayQueue::play_next(const std::vector<std::string>& paths, const std::vector<Span>& spans,
                              const std::string& origin)
{
    if (entries_.empty())
        return enqueue(paths, spans, origin);
    if (paths.empty())
        return 0;
    uint32_t k = uint32_t(paths.size());
    uint32_t at = current_row() + 1;
    uint16_t o = intern(origin);
    std::vector<Entry> add;
    for (size_t i = 0; i < paths.size(); i++)
        add.push_back(make(paths[i], spans, i, o));
    entries_.insert(entries_.begin() + at, add.begin(), add.end());
    if (!shuffle_) {
        identity();
    } else {
        for (uint32_t& v : order_)
            if (v >= at)
                v += k;
        for (uint32_t i = 0; i < k; i++)
            order_.insert(order_.begin() + slot_ + 1 + i, at + i);
    }
    rev_++;
    return k;
}

bool PlayQueue::remove_slot(uint32_t slot)
{
    if (slot >= entries_.size())
        return false;
    uint32_t row = order_[slot];
    entries_.erase(entries_.begin() + row);
    order_.erase(order_.begin() + slot);
    for (uint32_t& v : order_)
        if (v > row)
            v--;
    if (slot < slot_)
        slot_--;
    if (slot_ >= entries_.size())
        slot_ = entries_.empty() ? 0 : uint32_t(entries_.size()) - 1;
    rev_++;
    return true;
}

bool PlayQueue::move_slot(uint32_t slot, int dir)
{
    int64_t t = int64_t(slot) + dir;
    if (slot >= entries_.size() || t < 0 || t >= int64_t(entries_.size()) || dir == 0)
        return false;
    uint32_t to = uint32_t(t);
    if (shuffle_)
        std::swap(order_[slot], order_[to]);
    else
        std::swap(entries_[slot], entries_[to]);
    if (slot_ == slot)
        slot_ = to;
    else if (slot_ == to)
        slot_ = slot;
    rev_++;
    return true;
}

bool PlayQueue::select_slot(uint32_t slot)
{
    if (slot >= entries_.size())
        return false;
    slot_ = slot;
    return true;
}

bool PlayQueue::select_key(uint32_t key)
{
    int r = row_of_key(key);
    if (r < 0)
        return false;
    slot_ = slot_of(uint32_t(r));
    return true;
}

int PlayQueue::next_slot() const
{
    if (entries_.empty())
        return -1;
    if (slot_ + 1 < entries_.size())
        return int(slot_ + 1);
    return repeat_ == Repeat::All ? 0 : -1;
}

int PlayQueue::prev_slot() const
{
    if (entries_.empty())
        return -1;
    if (slot_ > 0)
        return int(slot_ - 1);
    return repeat_ == Repeat::All ? int(entries_.size()) - 1 : -1;
}

std::vector<uint32_t> PlayQueue::follow(uint32_t slot, uint32_t n) const
{
    std::vector<uint32_t> out;
    uint32_t c = count();
    if (!c)
        return out;
    for (uint32_t i = 1; out.size() < n; i++) {
        if (repeat_ == Repeat::One)
            out.push_back(slot);
        else if (repeat_ == Repeat::All)
            out.push_back((slot + i) % c);
        else if (slot + i < c)
            out.push_back(slot + i);
        else
            break;
    }
    return out;
}

std::vector<uint32_t> PlayQueue::upcoming(uint32_t n) const
{
    std::vector<uint32_t> out;
    uint32_t c = count();
    for (uint32_t i = 1; i < c && out.size() < n; i++) {
        if (slot_ + i < c)
            out.push_back(slot_ + i);
        else if (repeat_ == Repeat::All)
            out.push_back((slot_ + i) % c);
        else
            break;
    }
    return out;
}

}
