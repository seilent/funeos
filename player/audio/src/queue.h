#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace fa {

enum class Repeat : uint8_t { Off, All, One };

constexpr uint16_t kNoOrigin = 0xFFFF;
constexpr size_t kMaxOrigins = 0xFFFE;

struct Span {
    uint32_t begin_ms = 0, end_ms = 0;
    bool operator==(const Span& o) const { return begin_ms == o.begin_ms && end_ms == o.end_ms; }
};

struct RowBlock {
    explicit RowBlock(size_t n) : mem(new uint8_t[n]), cap(n) {}
    std::unique_ptr<uint8_t[]> mem;
    size_t cap, used = 0;
};

using RowBlocks = std::vector<std::shared_ptr<RowBlock>>;

constexpr size_t kRowFixed = 12;
constexpr size_t kRowPathMax = 0xFFFF;
constexpr size_t kRowBlock = 16 * 1024;
extern const uint8_t kNoRow[kRowFixed];

inline uint32_t row_len(const uint8_t* p)
{
    uint32_t n;
    memcpy(&n, p, 4);
    return n;
}

inline std::string_view row_path(const uint8_t* p)
{
    return std::string_view(reinterpret_cast<const char*>(p) + 4, row_len(p));
}

inline Span row_span(const uint8_t* p)
{
    Span s;
    memcpy(&s.begin_ms, p + 4 + row_len(p), 4);
    memcpy(&s.end_ms, p + 8 + row_len(p), 4);
    return s;
}

class Rows {
public:
    Rows() = default;
    explicit Rows(const std::vector<std::string>& paths, const std::vector<Span>& spans = {});
    Rows(Rows&&) = default;
    Rows& operator=(Rows&&) = default;
    Rows(const Rows&) = delete;
    Rows& operator=(const Rows&) = delete;

    size_t size() const { return at_.size(); }
    bool empty() const { return at_.empty(); }
    std::string_view path(size_t i) const { return row_path(at_[i]); }
    Span span(size_t i) const { return row_span(at_[i]); }
    bool spanned(size_t i) const { return !(span(i) == Span{}); }
    void push(std::string_view path, Span s);
    void set(size_t i, std::string_view path, Span s);
    void set_path(size_t i, std::string_view path) { set(i, path, span(i)); }
    void shift(size_t to, size_t from) { at_[to] = at_[from]; }
    void cut(size_t n) { at_.resize(n); }
    void make(const std::vector<uint32_t>& lens);
    char* room(size_t i, size_t len);
    void set_span(size_t i, Span s);
    void fail(size_t i);
    void adopt(std::shared_ptr<RowBlock> file, size_t n);
    void point(const uint8_t* p);
    void share(const Rows& o) { blocks_ = o.blocks_; }
    void take(const Rows& o, size_t i) { at_.push_back(o.at_[i]); }

private:
    friend class PlayQueue;
    RowBlocks blocks_;
    std::vector<const uint8_t*> at_;
};

class PlayQueue {
public:
    explicit PlayQueue(uint32_t seed = 1) : rng_(seed ? seed : 1) {}
    PlayQueue(PlayQueue&&) = default;
    PlayQueue& operator=(PlayQueue&&) = default;
    PlayQueue(const PlayQueue&) = delete;
    PlayQueue& operator=(const PlayQueue&) = delete;

    PlayQueue blank() const;
    bool operator==(const PlayQueue& o) const;

    void set(const std::vector<std::string>& paths, int start, bool shuffle, const std::vector<Span>& spans = {},
             const std::string& origin = {});
    void set(Rows&& rows, int start, bool shuffle, const std::string& origin = {});
    uint32_t set_blank(uint32_t n, int start, bool shuffle, const std::string& origin = {});
    void fill_row(uint32_t row, std::string_view path, Span s) { write(row, path, s); }
    void fill_rows(uint32_t k0, Rows&& rows);
    void set_shuffle(bool on);
    void set_repeat(Repeat r) { repeat_ = r; }
    bool set_order(const std::vector<uint32_t>& order);
    uint32_t enqueue(const std::vector<std::string>& paths, const std::vector<Span>& spans = {},
                     const std::string& origin = {});
    uint32_t play_next(const std::vector<std::string>& paths, const std::vector<Span>& spans = {},
                       const std::string& origin = {});
    uint32_t append_block(Rows&& rows, const std::string& origin = {});
    void tidy();
    bool set_origins(const std::vector<std::string>& table, const std::vector<uint16_t>& per_entry);
    bool clear_origin(const std::string& origin);
    bool remove_slot(uint32_t slot);
    bool move_slot(uint32_t slot, int dir);
    bool select_slot(uint32_t slot);
    bool select_key(uint32_t key);

    int next_slot() const;
    int prev_slot() const;
    std::vector<uint32_t> follow(uint32_t slot, uint32_t n) const;
    std::vector<uint32_t> upcoming(uint32_t n) const;

    uint32_t count() const { return uint32_t(entries_.size()); }
    size_t capacity() const { return entries_.capacity(); }
    template <class Add> void mem_regions(const Add& add) const
    {
        add("queue", entries_.data(), entries_.capacity() * sizeof(Entry));
        for (const auto& b : blocks_)
            add("queue.rows", b->mem.get(), b->cap);
        add("queue.order", order_.data(), order_.capacity() * sizeof(uint32_t));
    }
    bool empty() const { return entries_.empty(); }
    bool shuffle() const { return shuffle_; }
    Repeat repeat() const { return repeat_; }
    uint32_t current_slot() const { return slot_; }
    uint32_t current_row() const { return empty() ? 0 : order_[slot_]; }
    uint32_t row_at(uint32_t slot) const { return order_[slot]; }
    uint32_t slot_of(uint32_t row) const;
    int row_of_key(uint32_t key) const;
    std::string_view path(uint32_t row) const
    {
        const Entry& e = entries_[row];
        return std::string_view(reinterpret_cast<const char*>(e.p) + 4, e.len);
    }
    Span span(uint32_t row) const { return row_span(entries_[row].p); }
    const uint8_t* record(uint32_t row) const { return entries_[row].p; }
    size_t record_size(uint32_t row) const { return kRowFixed + entries_[row].len; }
    const RowBlocks& blocks() const { return blocks_; }
    void set_span(uint32_t row, Span s)
    {
        write(row, path(row), s);
        rev_++;
    }
    void set_path(uint32_t row, std::string_view path)
    {
        write(row, path, span(row));
        entries_[row].key = next_key_++;
        rev_++;
    }
    void move_path(uint32_t row, std::string_view path)
    {
        write(row, path, span(row));
        rev_++;
    }
    uint32_t key(uint32_t row) const { return entries_[row].key; }
    uint16_t origin_index(uint32_t row) const { return entries_[row].origin; }
    const std::string& origin(uint32_t row) const;
    const std::vector<std::string>& origins() const { return origins_; }
    const std::vector<uint32_t>& order() const { return order_; }
    uint32_t rev() const { return rev_; }
    void set_rev(uint32_t r) { rev_ = r; }
    uint32_t sets() const { return sets_; }

private:
    struct Entry {
        const uint8_t* p;
        uint32_t key;
        uint16_t len, origin;
    };
    uint32_t random(uint32_t n);
    void identity();
    uint16_t clear_for(size_t n, const std::string& origin);
    void arrange(int start, bool shuffle);
    void shuffle_after(uint32_t first);
    uint16_t intern(const std::string& origin);
    Entry make(const uint8_t* p, uint16_t origin) { return Entry{p, next_key_++, uint16_t(row_len(p)), origin}; }
    void write(uint32_t row, std::string_view path, Span s);
    void own(RowBlocks& more);
    std::vector<Entry> records(const std::vector<std::string>& paths, const std::vector<Span>& spans,
                               uint16_t origin);

    RowBlocks blocks_;
    std::vector<Entry> entries_;
    std::vector<uint32_t> order_;
    std::vector<std::string> origins_;
    uint32_t slot_ = 0;
    bool shuffle_ = false;
    Repeat repeat_ = Repeat::Off;
    uint32_t rng_;
    uint32_t next_key_ = 1;
    uint32_t rev_ = 0;
    uint32_t sets_ = 0;
};

}
