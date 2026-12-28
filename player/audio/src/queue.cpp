#include "queue.h"
#include <algorithm>

namespace fa {

const uint8_t kNoRow[kRowFixed] = {};

namespace {

uint8_t* row_room(RowBlocks& blocks, size_t n)
{
    if (blocks.empty() || blocks.back()->cap - blocks.back()->used < n)
        blocks.push_back(std::make_shared<RowBlock>(std::max(n, kRowBlock)));
    RowBlock& b = *blocks.back();
    uint8_t* w = b.mem.get() + b.used;
    b.used += n;
    return w;
}

void put_row(uint8_t* w, std::string_view path, Span s)
{
    uint32_t n = uint32_t(path.size());
    memcpy(w, &n, 4);
    memcpy(w + 4, path.data(), n);
    memcpy(w + 4 + n, &s.begin_ms, 4);
    memcpy(w + 8 + n, &s.end_ms, 4);
}

const uint8_t* add_row(RowBlocks& blocks, std::string_view path, Span s)
{
    if (path.size() > kRowPathMax || (path.empty() && s == Span{}))
        return kNoRow;
    uint8_t* w = row_room(blocks, kRowFixed + path.size());
    put_row(w, path, s);
    return w;
}

Span span_at(const std::vector<Span>& spans, size_t i) { return i < spans.size() ? spans[i] : Span{}; }

}

Rows::Rows(const std::vector<std::string>& paths, const std::vector<Span>& spans)
{
    std::vector<uint32_t> lens(paths.size());
    for (size_t i = 0; i < paths.size(); i++)
        lens[i] = uint32_t(std::min<size_t>(paths[i].size(), UINT32_MAX));
    make(lens);
    for (size_t i = 0; i < paths.size(); i++)
        if (char* w = room(i, paths[i].size())) {
            memcpy(w, paths[i].data(), paths[i].size());
            set_span(i, span_at(spans, i));
        }
}

void Rows::push(std::string_view path, Span s) { at_.push_back(add_row(blocks_, path, s)); }

void Rows::set(size_t i, std::string_view path, Span s) { at_[i] = add_row(blocks_, path, s); }

void Rows::make(const std::vector<uint32_t>& lens)
{
    auto fits = [](uint32_t n) { return n > kRowPathMax ? 0 : n; };
    size_t bytes = 0;
    for (uint32_t n : lens)
        bytes += kRowFixed + fits(n);
    blocks_.clear();
    at_.clear();
    at_.reserve(lens.size());
    if (lens.empty())
        return;
    auto b = std::make_shared<RowBlock>(bytes);
    uint8_t* w = b->mem.get();
    for (uint32_t len : lens) {
        uint32_t n = fits(len);
        memcpy(w, &n, 4);
        memset(w + 4 + n, 0, 8);
        at_.push_back(w);
        w += kRowFixed + n;
    }
    b->used = bytes;
    blocks_.push_back(std::move(b));
}

char* Rows::room(size_t i, size_t len)
{
    if (len > kRowPathMax)
        return nullptr;
    uint8_t* w = const_cast<uint8_t*>(at_[i]);
    if (row_len(w) != len) {
        uint32_t n = uint32_t(len);
        w = row_room(blocks_, kRowFixed + len);
        memcpy(w, &n, 4);
        memset(w + 4 + n, 0, 8);
        at_[i] = w;
    }
    return reinterpret_cast<char*>(w) + 4;
}

void Rows::set_span(size_t i, Span s)
{
    if (at_[i] == kNoRow)
        return;
    uint8_t* w = const_cast<uint8_t*>(at_[i]) + 4 + row_len(at_[i]);
    memcpy(w, &s.begin_ms, 4);
    memcpy(w + 4, &s.end_ms, 4);
}

void Rows::fail(size_t i)
{
    if (row_len(at_[i]))
        at_[i] = kNoRow;
}

void Rows::adopt(std::shared_ptr<RowBlock> file, size_t n)
{
    blocks_.assign(1, std::move(file));
    at_.clear();
    at_.reserve(n);
}

void Rows::point(const uint8_t* p) { at_.push_back(row_len(p) > kRowPathMax ? kNoRow : p); }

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
        if (a.len != b.len || a.key != b.key || a.origin != b.origin || memcmp(a.p, b.p, kRowFixed + a.len))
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
    RowBlocks().swap(blocks_);
    entries_.reserve(n);
    order_.reserve(n);
    origins_.clear();
    sets_++;
    return intern(origin);
}

void PlayQueue::write(uint32_t row, std::string_view path, Span s)
{
    Entry& e = entries_[row];
    e.p = add_row(blocks_, path, s);
    e.len = uint16_t(row_len(e.p));
}

void PlayQueue::own(RowBlocks& more)
{
    for (auto& b : more)
        blocks_.push_back(std::move(b));
    more.clear();
}

std::vector<PlayQueue::Entry> PlayQueue::records(const std::vector<std::string>& paths,
                                                 const std::vector<Span>& spans, uint16_t origin)
{
    std::vector<Entry> out;
    out.reserve(paths.size());
    size_t bytes = 0;
    for (const std::string& p : paths)
        bytes += p.size() > kRowPathMax ? 0 : kRowFixed + p.size();
    if (bytes > kRowBlock)
        blocks_.push_back(std::make_shared<RowBlock>(bytes));
    for (size_t i = 0; i < paths.size(); i++)
        out.push_back(make(add_row(blocks_, paths[i], span_at(spans, i)), origin));
    return out;
}

void PlayQueue::set(const std::vector<std::string>& paths, int start, bool shuffle, const std::vector<Span>& spans,
                    const std::string& origin)
{
    set(Rows(paths, spans), start, shuffle, origin);
}

void PlayQueue::set(Rows&& rows, int start, bool shuffle, const std::string& origin)
{
    uint16_t o = clear_for(rows.size(), origin);
    for (const uint8_t* p : rows.at_)
        entries_.push_back(make(p, o));
    own(rows.blocks_);
    std::vector<const uint8_t*>().swap(rows.at_);
    arrange(start, shuffle);
}

uint32_t PlayQueue::set_blank(uint32_t n, int start, bool shuffle, const std::string& origin)
{
    uint16_t o = clear_for(n, origin);
    uint32_t k0 = next_key_;
    for (uint32_t i = 0; i < n; i++)
        entries_.push_back(make(kNoRow, o));
    arrange(start, shuffle);
    return k0;
}

void PlayQueue::fill_rows(uint32_t k0, Rows&& rows)
{
    for (Entry& e : entries_) {
        uint32_t i = e.key - k0;
        if (i >= rows.size())
            continue;
        const uint8_t* p = rows.at_[i];
        if (e.len && (row_len(p) != e.len || memcmp(p, e.p, kRowFixed + e.len)))
            continue;
        e.p = p;
        e.len = uint16_t(row_len(p));
    }
    own(rows.blocks_);
    std::vector<const uint8_t*>().swap(rows.at_);
}

void PlayQueue::tidy()
{
    constexpr size_t kDeadMin = 256 * 1024;
    struct Range {
        uintptr_t from, to;
        size_t block;
    };
    std::vector<Range> at;
    at.reserve(blocks_.size());
    for (size_t b = 0; b < blocks_.size(); b++) {
        uintptr_t from = uintptr_t(blocks_[b]->mem.get());
        at.push_back({from, from + blocks_[b]->used, b});
    }
    std::sort(at.begin(), at.end(), [](const Range& a, const Range& b) { return a.from < b.from; });
    std::vector<uint8_t> live(blocks_.size(), 0);
    size_t all = 0, used = 0;
    Range in{0, 0, 0};
    for (const Entry& e : entries_) {
        if (e.p == kNoRow)
            continue;
        uintptr_t p = uintptr_t(e.p);
        if (p < in.from || p >= in.to) {
            in = *(std::upper_bound(at.begin(), at.end(), p, [](uintptr_t v, const Range& a) { return v < a.from; }) -
                   1);
            live[in.block] = 1;
        }
        all += kRowFixed + e.len;
    }
    size_t n = 0;
    for (size_t b = 0; b < blocks_.size(); b++) {
        if (!live[b])
            continue;
        used += blocks_[b]->used;
        if (n != b)
            blocks_[n] = std::move(blocks_[b]);
        n++;
    }
    blocks_.resize(n);
    if (used <= all || used - all <= all / 4 + kDeadMin)
        return;
    auto one = std::make_shared<RowBlock>(all);
    for (Entry& e : entries_) {
        if (e.p == kNoRow)
            continue;
        uint8_t* w = one->mem.get() + one->used;
        memcpy(w, e.p, kRowFixed + e.len);
        one->used += kRowFixed + e.len;
        e.p = w;
    }
    blocks_.assign(1, std::move(one));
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
    std::vector<Entry> more = records(paths, spans, intern(origin));
    entries_.reserve(entries_.size() + paths.size());
    order_.reserve(entries_.size() + paths.size());
    entries_.insert(entries_.end(), more.begin(), more.end());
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

uint32_t PlayQueue::append_block(Rows&& rows, const std::string& origin)
{
    uint32_t first = uint32_t(entries_.size());
    if (rows.empty())
        return first;
    uint16_t o = intern(origin);
    entries_.reserve(entries_.size() + rows.size());
    order_.reserve(entries_.size() + rows.size());
    for (const uint8_t* p : rows.at_) {
        entries_.push_back(make(p, o));
        order_.push_back(uint32_t(entries_.size() - 1));
    }
    own(rows.blocks_);
    std::vector<const uint8_t*>().swap(rows.at_);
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
    std::vector<Entry> add = records(paths, spans, intern(origin));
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
